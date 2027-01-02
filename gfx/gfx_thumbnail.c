/* Copyright  (C) 2010-2019 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (gfx_thumbnail.c).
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

#include <memory/mem_stats.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include <features/features_cpu.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>
#include <streams/image_texture_file.h>
#include <formats/image.h>
#include <queues/task_queue.h>

#include "gfx_display.h"
#include "gfx_anim_preview.h"
#include "gfx_media_player.h"
#include "gfx_media_cpu.h"
#include "gfx_animation.h"
#include <formats/data_transfer.h>

#include "gfx_surface.h"
#include "gfx_instrument.h"
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
#include "gfx_music_player.h"
#include <audio/audio_mixer.h>
#include "gfx_music_gpu.h"
#include "gfx_music_visualizer.h"
#endif
#include "gfx_thumbnail.h"
#ifdef HAVE_MENU_DVD
#include "gfx_dvd_player.h"
#endif
#include "gfx_media_controls.h"
#include "gfx_thumbnail_results.h"
#include "../frontend/frontend_driver.h"

#if (defined(HAVE_RWEBM) || defined(HAVE_RMP4)) && \
      defined(HAVE_AUDIOMIXER) && \
      (defined(HAVE_ROPUS) || defined(HAVE_RVORBIS) || defined(HAVE_RAAC) || defined(HAVE_RMP3) \
       || defined(HAVE_RLPCM) || defined(HAVE_RFLAC))
#ifdef HAVE_RWEBM
#include <formats/rwebm_audio.h>
#endif
#ifdef HAVE_RMP4
#include <formats/rmp4_audio.h>
#endif
#include <audio/audio_mixer.h>
#include "../audio/audio_driver.h"
#endif

/* Playback - pacing, loops, the decode worker - is video_player's;
 * the surface side of it gfx_surface_player's. */

#include "../configuration.h"
#include "../msg_hash.h"
#include "../paths.h"
#include "../file_path_special.h"


#ifdef HAVE_MENU
/* Only for the playlist/state-name helper far below, which reads
 * menu_state directly.  The animation pacing above takes the frame's
 * time as a parameter and needs nothing from the menu. */
#include "../menu/menu_driver.h"
#include "../menu/menu_media_browser.h"
#endif

#include "../tasks/tasks_internal.h"
#include <compat/strl.h>

#define DEFAULT_GFX_THUMBNAIL_STREAM_DELAY  (50.0f) /* ms */
#define DEFAULT_GFX_THUMBNAIL_FADE_DURATION 166.66667f

/* The thumbnail .status field is atomically-typed (see the
 * gfx_thumbnail_t comment in gfx_thumbnail.h).  Reads and writes
 * therefore must go through the retro_atomic API rather than
 * plain assignment / dereference; on the C11 stdatomic and C++11
 * std::atomic backends, plain access to such a field is illegal.
 *
 * The two cross-thread sites in this file are noted at the
 * call sites:
 *  - The release-stores in gfx_thumbnail_handle_upload publish
 *    prior texture / width / height writes.
 *  - The acquire-load in gfx_thumbnail_draw pairs with those.
 * All other accesses are single-threaded; they go through the
 * retro_atomic API only because the field's atomic-typed
 * storage requires it.  The cost on weak-memory ARM/PowerPC is
 * one extra ldar/stlr per cold-path access; on x86 TSO the
 * barriers compile out entirely.
 *
 * The wrappers are static-inline (rather than function-like
 * macros) so callers have a clear function boundary.  GCC 13+
 * at -O3 emits a spurious -Wstringop-overflow on the inlined
 * __atomic_* primitive when called from gfx_thumbnail_request,
 * because the optimiser cannot prove the @c thumbnail argument
 * non-NULL across every `goto end:` flow-graph path; the
 * suppression below is a targeted fix that does not affect
 * codegen.  No effect on non-GCC backends. */

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#  define GFX_THUMB_STATUS_DIAG_PUSH \
   _Pragma("GCC diagnostic push") \
   _Pragma("GCC diagnostic ignored \"-Wstringop-overflow\"")
#  define GFX_THUMB_STATUS_DIAG_POP \
   _Pragma("GCC diagnostic pop")
#else
#  define GFX_THUMB_STATUS_DIAG_PUSH
#  define GFX_THUMB_STATUS_DIAG_POP
#endif

GFX_THUMB_STATUS_DIAG_PUSH
static INLINE void gfx_thumb_status_store(
      retro_atomic_int_t *ptr, enum gfx_thumbnail_status val)
{
   retro_atomic_store_release_int(ptr, (int)val);
}

static INLINE enum gfx_thumbnail_status gfx_thumb_status_load(
      retro_atomic_int_t *ptr)
{
   return (enum gfx_thumbnail_status)retro_atomic_load_acquire_int(ptr);
}
GFX_THUMB_STATUS_DIAG_POP

#define GFX_THUMB_STATUS_STORE(ptr, val) gfx_thumb_status_store((ptr), (val))
#define GFX_THUMB_STATUS_LOAD(ptr)       gfx_thumb_status_load((ptr))

/* A still parked instead of uploaded (gfx_thumbnail_park_requests):
 * the decoded image, kept for as long as content is loaded and
 * uploaded from here, pixels borrowed, by every request for its path
 * meanwhile. dying: dropped while an upload still reads it, so the
 * completion frees it. */
typedef struct
{
   struct texture_image img;
   struct gfx_thumbnail_tag *owner; /* owns the path until eviction */
   unsigned downscale_cap;
   uint8_t inflight;             /* uploads reading the pixels */
   bool dying;
} gfx_thumbnail_parked_t;

/* Utility structure, sent as userdata when pushing
 * an image load */
typedef struct gfx_thumbnail_tag
{
   uint64_t list_id;
   gfx_thumbnail_t *thumbnail;
   gfx_thumbnail_parked_t *parked; /* landing from this slot */
   const char *path;
   unsigned upscale_threshold;
   bool park;                    /* land parked, not uploaded */
   bool still_webp;              /* header ruled out animation */
   uint8_t index;                /* tag within its allocation */
   uint8_t refs;                 /* live tags, in the first tag only */
} gfx_thumbnail_tag_t;

/* Browser posters also report metadata. Keep it out of ordinary still
 * requests, including tags retained by the parked image cache. */
typedef struct
{
   gfx_thumbnail_tag_t tag;
   int64_t *duration;
   uint64_t *bytes;
   uint64_t file_hash;
} gfx_poster_tag_t;

/* Queued requests outlive the caller's path. Keep a copy with the tag
 * so cancellation and completion still release both with one free. */
static gfx_thumbnail_tag_t *gfx_thumbnail_new_tag(const char *path, size_t len,
      size_t header, size_t extra)
{
   gfx_thumbnail_tag_t *tag;
   char *copy;
   if (extra >= (size_t)-1 - header || len >= (size_t)-1 - header - extra)
      return NULL;
   tag = (gfx_thumbnail_tag_t*)malloc(header + len + 1 + extra);
   if (!tag)
      return NULL;
   copy = (char*)tag + header;
   memcpy(copy, path, len + 1);
   tag->path = copy;
   tag->index = 0;
   tag->refs = 1;
   return tag;
}


/* Stills asked for during a frame wait here for the frame's end, when
 * they go to the task queue as sets of as many as there are cores to
 * decode them at once (gfx_thumbnail_flush_requests) */
#define GFX_THUMB_SET_MAX     8
#define GFX_THUMB_PENDING_MAX 64
/* Also the image set's callback data array. The task copies the
 * pointers during submission, so the slots can be reused next frame. */
static void    *gfx_thumb_pending[GFX_THUMB_PENDING_MAX];
static unsigned gfx_thumb_pending_n;


/* A pending group contains an array of tags followed by their paths.
 * Only the menu thread appends and releases tags. Workers read paths
 * and list IDs until their respective completion callbacks. */
static gfx_thumbnail_tag_t *gfx_thumb_group;

static void gfx_thumbnail_release_tag(gfx_thumbnail_tag_t *tag)
{
   gfx_thumbnail_tag_t *first = tag - tag->index;
   if (!--first->refs)
      free(first);
}

static gfx_thumbnail_state_t gfx_thumb_st = {0}; /* uint64_t alignment */

/* Stills requested while parking is on land here decoded instead of
 * uploaded, the image moved in whole. Every later request for the same
 * path uploads it from here, with no read or decode, until content
 * is closed or the menu torn down. */
#define GFX_THUMB_PARKED_MAX 4

static gfx_thumbnail_parked_t gfx_thumb_parked[GFX_THUMB_PARKED_MAX];
static unsigned gfx_thumb_parked_n;     /* slots holding a live image */
static unsigned gfx_thumb_parked_next;
static bool     gfx_thumb_parking;

/* The thumbnail a live source feeds, one at a time, and what ends the
 * source when the thumbnail resets; the quarter turns of the frame on
 * its way, one at a time, as the surface takes no other until it
 * lands. */
static gfx_thumbnail_t           *gfx_thumb_live;
static gfx_thumbnail_live_end_t   gfx_thumb_live_end;
static void                      *gfx_thumb_live_user;
static unsigned                   gfx_thumb_live_turns;

#define GFX_THUMB_PARKED_LIVE(p) ((p)->img.pixels && !(p)->dying)

static void gfx_thumbnail_parked_drop(gfx_thumbnail_parked_t *p)
{
   if (!GFX_THUMB_PARKED_LIVE(p))
      return;
   gfx_thumb_parked_n--;
   /* Pending uploads borrow only the pixels. */
   free(p->owner);
   p->owner = NULL;
   if (p->inflight)
   {
      p->dying = true;
      return;
   }
   image_texture_free(&p->img);
   p->img.pixels = NULL;
}

/* An upload is done reading a parked image */
static void gfx_thumbnail_parked_done(void *payload)
{
   gfx_thumbnail_parked_t *p = (gfx_thumbnail_parked_t*)payload;
   if (--p->inflight || !p->dying)
      return;
   image_texture_free(&p->img);
   p->img.pixels = NULL;
   p->dying      = false;
}

/* Takes @tag and @img, the struct included. A path already parked is replaced,
 * else a free slot is used, else the oldest. False, both left
 * with the caller, when the oldest is still being read. */
static bool gfx_thumbnail_park_image(gfx_thumbnail_tag_t *tag,
      struct texture_image *img)
{
   unsigned i;
   gfx_thumbnail_parked_t *p = NULL;
   for (i = 0; i < GFX_THUMB_PARKED_MAX; i++)
      if (     GFX_THUMB_PARKED_LIVE(&gfx_thumb_parked[i])
            && string_is_equal(gfx_thumb_parked[i].owner->path, tag->path))
         p = &gfx_thumb_parked[i];
   for (i = 0; !p && i < GFX_THUMB_PARKED_MAX; i++)
      if (!gfx_thumb_parked[i].img.pixels)
         p = &gfx_thumb_parked[i];
   if (!p)
      p = &gfx_thumb_parked[gfx_thumb_parked_next++ % GFX_THUMB_PARKED_MAX];
   gfx_thumbnail_parked_drop(p);
   if (p->img.pixels)
      return false;
   p->img               = *img;
   p->downscale_cap     = gfx_thumbnail_downscale_cap();
   p->owner             = tag;
   gfx_thumb_parked_n++;
   memset(img, 0, sizeof(*img));
   return true;
}

void gfx_thumbnail_park_requests(bool park)
{
   gfx_thumb_parking = park;
}

void gfx_thumbnail_parked_free(void)
{
   unsigned i;
   for (i = 0; gfx_thumb_parked_n && i < GFX_THUMB_PARKED_MAX; i++)
      gfx_thumbnail_parked_drop(&gfx_thumb_parked[i]);
}

gfx_thumbnail_state_t *gfx_thumb_get_ptr(void)
{
   return &gfx_thumb_st;
}

/* Setters */

/* When streaming thumbnails, sets time in ms that an
 * entry must be on screen before an image load is
 * requested
 * > if 'delay' is negative, default value is set */
void gfx_thumbnail_set_stream_delay(float delay)
{
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;

   p_gfx_thumb->stream_delay = (delay >= 0.0f) ?
         delay : DEFAULT_GFX_THUMBNAIL_STREAM_DELAY;
}

/* Sets duration in ms of the thumbnail 'fade in'
 * animation
 * > If 'duration' is negative, default value is set */
void gfx_thumbnail_set_fade_duration(float duration)
{
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;

   p_gfx_thumb->fade_duration = (duration >= 0.0f) ?
         duration : DEFAULT_GFX_THUMBNAIL_FADE_DURATION;
}

/* Specifies whether 'fade in' animation should be
 * triggered for missing thumbnails
 * > When 'true', allows menu driver to animate
 *   any 'thumbnail unavailable' notifications */
void gfx_thumbnail_set_fade_missing(bool fade_missing)
{
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;

   p_gfx_thumb->fade_missing = fade_missing;
}

/* Callbacks */

/* Fade animation callback - simply resets thumbnail
 * 'fade_active' status */
static void gfx_thumbnail_fade_cb(void *userdata)
{
   gfx_thumbnail_t *thumbnail = (gfx_thumbnail_t*)userdata;
   if (thumbnail)
      thumbnail->flags &= ~GFX_THUMB_FLAG_FADE_ACTIVE;
}

/* Initialises thumbnail 'fade in' animation */
/* The channel order a decode should produce: what the driver that is
 * up wants, asked through the surface layer rather than read from the
 * display flag, so every producer has one place to ask. Main thread,
 * beside the decode it is asked for. */
static bool gfx_thumbnail_use_rgba(void)
{
   gfx_surface_requirements_t req;
   if (!gfx_surface_query_requirements(0, &req))
      return false;
   return req.rgba;
}

/* A thumbnail's still is uploaded through its surface, which takes
 * half floats where the driver offers them: an HDR video's still may
 * come as linear scRGB (TASK_IMAGE_LOAD_HDR). */
#define GFX_THUMBNAIL_LOAD_FLAGS ((gfx_thumbnail_use_rgba() \
      ? TASK_IMAGE_LOAD_RGBA : 0) | TASK_IMAGE_LOAD_HDR)

static void gfx_thumbnail_init_fade(
      gfx_thumbnail_state_t *p_gfx_thumb,
      gfx_thumbnail_t *thumbnail)
{
   /* Sanity check */
   if (!thumbnail)
      return;

   /* A 'fade in' animation is triggered if:
    * - Thumbnail is available
    * - Thumbnail is missing and 'fade_missing' is enabled */
   if (   (GFX_THUMB_STATUS_LOAD(&thumbnail->status) == GFX_THUMBNAIL_STATUS_AVAILABLE)
       || (p_gfx_thumb->fade_missing
       && (GFX_THUMB_STATUS_LOAD(&thumbnail->status) == GFX_THUMBNAIL_STATUS_MISSING)))
   {
      if (p_gfx_thumb->fade_duration > 0.0f && !runloop_is_content_switching()
#ifdef HAVE_MENU
            && !menu_driver_media_startup_token()
#endif
            )
      {
         gfx_animation_ctx_entry_t animation_entry;

         if (thumbnail->flags & GFX_THUMB_FLAG_FADE_ACTIVE)
            return;
         thumbnail->alpha                 = 0.0f;

         animation_entry.easing_enum      = EASING_OUT_QUAD;
         animation_entry.tag              = (uintptr_t)&thumbnail->alpha;
         animation_entry.duration         = p_gfx_thumb->fade_duration;
         animation_entry.target_value     = 1.0f;
         animation_entry.subject          = &thumbnail->alpha;
         animation_entry.cb               = gfx_thumbnail_fade_cb;
         animation_entry.userdata         = thumbnail;

         if (gfx_animation_push(&animation_entry))
            thumbnail->flags |= GFX_THUMB_FLAG_FADE_ACTIVE;
         else
            thumbnail->alpha = 1.0f;
      }
      else
         thumbnail->alpha = 1.0f;
   }
}

/* Used to process thumbnail data following completion
 * of image load task */
/* ---- Animated thumbnails ----
 * Control flow runs on the main thread only: the animation is opened
 * from the (main-thread) upload callback, advanced from the
 * (main-thread) stream request/process functions, and torn down from
 * gfx_thumbnail_reset. The video thread never touches these fields;
 * it only snapshots 'texture', which is replaced with the usual
 * load-new / unload-old sequence whose GPU side is serialised onto
 * the video thread by the texture command queue.
 *
 * The playback - the clock, loops, catch-up and the decode, on a
 * shared worker where the build has one - is a gfx_surface_player's,
 * which decodes into the thumbnail's surface. Closing the animation
 * frees the player first, which takes its decodes back from the
 * worker, so teardown never frees a stream under it. */

/* Refuse to animate anything larger than this many canvas pixels or
 * a file larger than this (the file buffer is held for the lifetime
 * of the animation). Decode COST does not need a tight cap here: the
 * player's per-vsync budget already makes large animations lower
 * their own frame rate instead of stalling the menu, so the pixel cap
 * bounds memory for the canvas and a worst-case full-frame backup.
 * Admit anything up to a full 4K canvas - which also covers tall
 * portrait sources like 1920x2880 - and leave everything beyond that
 * as a static image. */
#define GFX_THUMB_ANIM_MAX_PIXELS   (3840 * 2160)
/* The file cap was originally sized for animated WebP, where 64 MiB is
 * already enormous; WebM videos (which also gate the file-browser
 * preview path through this constant) routinely exceed that, so admit
 * up to 256 MiB. The cost is transient: the buffer is only held while
 * the entry's animation is actually on screen, and only for files the
 * user deliberately highlighted. Anything larger is left with no
 * preview rather than risking an allocation spike on a multi-GiB
 * movie. */
#define GFX_THUMB_ANIM_MAX_FILE     (256 * 1024 * 1024)
/* When the platform can report free memory the caps above become the
 * fallback and admission scales with the heap instead: an animation may
 * pin at most a quarter of the reported free memory, bounded by an
 * absolute ceiling so a workstation with tens of gigabytes free does
 * not synchronously slurp a multi-gigabyte movie for a hover preview. */
#define GFX_THUMB_ANIM_ABS_MAX_FILE (1024 * 1024 * 1024)
/* Sliding-window sizing for the file-browser animation path.  KEEP is
 * the permanently resident head (container header plus index: an MP4
 * moov or a WebM cues block sits here and is revisited on every loop).
 * LOOKAHEAD is committed ahead of the decoder's byte frontier and
 * MARGIN behind it - the margin must exceed the largest single frame's
 * packet so a decommit can never overtake a read the decoder is still
 * inside.  Measured single-frame frontier steps on 4K H.264 stay in
 * the low tens of KiB, so 8 MiB of margin is three orders of headroom.
 */
#define GFX_THUMB_ANIM_WINDOW_KEEP  (4 * 1024 * 1024)
#define GFX_THUMB_ANIM_WINDOW_AHEAD (8 * 1024 * 1024)
#define GFX_THUMB_ANIM_WINDOW_BACK  (8 * 1024 * 1024)
/* Preview audio's own window over the same file.  The head must hold
 * the container metadata for the stream's whole life (the AAC arm
 * borrows the AudioSpecificConfig out of the moov, and a loop rewinds
 * through it), so it is sized from the media floor plus slack rather
 * than fixed.  LOOKAHEAD is what the feeder keeps committed ahead of
 * the decoder's compressed frontier: at the 255 kbps of a typical
 * stereo AAC track that is ~66 seconds of audio, against a feeder
 * that ticks once per menu frame, so the decoder reaching the bound
 * is a theoretical case rather than a paced one.  MARGIN trails it. */
/* Ceiling on the bytes either feeder reads in ONE animate() tick.
 * Both feeders run on the main thread, and window_extend performs its
 * read synchronously, so before this cap the first tick after an open
 * - and the first tick after every loop of a looping video - read the
 * whole lookahead in one filestream_read: 8 MiB on the video window,
 * a 400 ms frame stall on 20 MB/s storage, repeated at every lap.
 * The budget spreads the same catch-up over consecutive vsyncs; the
 * bytes that end up resident are identical, only never all at once.
 *
 * The values are rates, not tastes: at 60 ticks/s these sustain
 * 30 MB/s of video and 15 MB/s of audio, an order of magnitude above
 * any stream a thumbnail previews (a 100 Mbps master needs 12.5 MB/s;
 * preview audio tops out three decimal orders below its budget), so
 * the feeder gains on the decoder every tick it is behind and the
 * steady state is unchanged.  The catch-up case the budget must not
 * touch - a frontier behind the consumer, where pacing means faulting
 * - is exempted inside feed_budget itself, not here. */
#define GFX_THUMB_ANIM_FEED_BUDGET  (512 * 1024)
#define GFX_THUMB_AUDIO_FEED_BUDGET (256 * 1024)

#define GFX_THUMB_AUDIO_WINDOW_KEEP (2 * 1024 * 1024)
#define GFX_THUMB_AUDIO_HEAD_SLACK  (1 * 1024 * 1024)
#define GFX_THUMB_AUDIO_LOOKAHEAD   (2 * 1024 * 1024)
#define GFX_THUMB_AUDIO_MARGIN      (1 * 1024 * 1024)
/* Ceiling on that head.  The floor is only a proxy for where the
 * metadata ends - it is the first sample's offset, which in a normal
 * file sits just past the moov but in one whose media starts far in
 * is nowhere near it.  Sizing the permanently resident head from an
 * unclamped floor would commit gigabytes for a preview.  Past this,
 * open with the clamp and let the decoder's bounded open decline:
 * a container whose metadata will not fit simply gets no audio. */
#define GFX_THUMB_AUDIO_HEAD_MAX    (32 * 1024 * 1024)
/* Preview audio: decode the animated thumbnail's audio track and loop
 * it through the audio mixer while the animation is shown. */
#if (defined(HAVE_RWEBM) || defined(HAVE_RMP4)) && \
      defined(HAVE_AUDIOMIXER) && \
      (defined(HAVE_ROPUS) || defined(HAVE_RVORBIS) || defined(HAVE_RAAC) || defined(HAVE_RMP3) \
       || defined(HAVE_RLPCM) || defined(HAVE_RFLAC))
#define GFX_THUMB_PREVIEW_AUDIO 1
/* The mixer streams the audio track and decodes on the flush, so no
 * PCM is buffered up front and the clip is not length-capped. */
#define GFX_THUMB_PREVIEW_AUDIO_NAME   "__gfx_thumb_preview"
#endif




/* The threads the preview may use now: the setting, unless a core is
 * running under the menu - content loaded and not paused - in which
 * case one, so that a 4K preview does not take the cores the game is
 * on. */
unsigned gfx_thumbnail_anim_threads_wanted(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   if (     (runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING)
         && !(runloop_st->flags & RUNLOOP_FLAG_PAUSED))
      return 1;
   return config_get_ptr()->uints.menu_thumbnail_preview_threads;
}

typedef struct gfx_thumbnail_anim_lifetime
{
   struct gfx_thumbnail_anim_lifetime *next;
   gfx_surface_player_t *player;
   void *surface;
   gfx_surface_t *poster;
   unsigned poster_dims; /* Nonzero for a poster restored on deselection. */
   uint8_t poster_turns;
   gfx_anim_preview_t *session;
   void *stream;
   void *buf;
   struct data_transfer *dt;
   enum image_type_enum type;
} gfx_thumbnail_anim_lifetime_t;

static gfx_thumbnail_anim_lifetime_t *gfx_thumb_retired;

static void gfx_thumbnail_anim_dispose(gfx_thumbnail_anim_lifetime_t *life)
{
   gfx_surface_player_free(life->player);
   gfx_surface_free((gfx_surface_t*)life->surface);
   gfx_anim_preview_release(life->session);
   image_transfer_anim_stream_free(life->stream, life->type);
   if (life->dt)
      data_transfer_free(life->dt);
   else
      free(life->buf);
   free(life);
}

static void gfx_thumbnail_anim_reap(void)
{
   gfx_thumbnail_anim_lifetime_t **link = &gfx_thumb_retired;
   gfx_media_cpu_reap();
   while (*link)
   {
      gfx_thumbnail_anim_lifetime_t *life = *link;
      if (video_player_stop(life->player->vp))
      {
         *link = life->next;
         gfx_thumbnail_anim_dispose(life);
      }
      else
         link = &life->next;
   }
}

void gfx_thumbnail_anim_worker_deinit(void)
{
   video_player_worker_deinit();
   gfx_thumbnail_anim_reap();
}

static void gfx_thumbnail_anim_retired_release(void *user,
      gfx_surface_t *surface, unsigned slot)
{
   gfx_thumbnail_anim_lifetime_t *life = (gfx_thumbnail_anim_lifetime_t*)user;
   if (life && life->player)
      video_player_slot_released(life->player->vp, slot);
   if (surface->imported && surface->dropped && surface->import.abandon)
      surface->import.abandon(surface->import.owner, surface->import.done,
            surface->import.done_value);
   gfx_thumbnail_anim_reap();
}

static void gfx_thumbnail_anim_close(gfx_thumbnail_t *thumbnail)
{
   gfx_thumbnail_anim_lifetime_t *life =
      (gfx_thumbnail_anim_lifetime_t*)thumbnail->anim_lifetime;
   if (life)
   {
      gfx_surface_t *poster = life->poster;
      /* Publish the original still before retiring the video texture. */
      if (poster && life->poster_dims)
      {
         thumbnail->texture = poster->handle;
         thumbnail->dims = life->poster_dims;
         thumbnail->flags = (thumbnail->flags & ~GFX_THUMB_FLAG_TURNS)
               | life->poster_turns;
      }
      life->poster = NULL;
      life->player  = (gfx_surface_player_t*)thumbnail->anim_player;
      life->session = (gfx_anim_preview_t*)thumbnail->anim_sess;
      life->stream  = thumbnail->anim;
      life->buf     = thumbnail->anim_buf;
      life->dt      = thumbnail->anim_dt;
      life->type    = (enum image_type_enum)thumbnail->anim_type;
      gfx_anim_preview_audio_stop(life->session);
      if (!life->player || video_player_stop(life->player->vp))
         gfx_thumbnail_anim_dispose(life);
      else
      {
         gfx_surface_t *surface = (gfx_surface_t*)thumbnail->anim_surface;
         /* The decoder still borrows slots and its window feeder. */
         life->surface = surface;
         life->player->surface = &life->surface;
         if (surface)
         {
            surface->release = gfx_thumbnail_anim_retired_release;
            surface->user = life;
         }
         thumbnail->anim_surface = NULL;
         if (!poster)
            thumbnail->texture = 0;
         life->next = gfx_thumb_retired;
         gfx_thumb_retired = life;
      }
      /* A preview ended or was cancelled. Its surface is either
       * retired above or still ours to drop. */
      if (poster)
      {
         gfx_surface_free((gfx_surface_t*)thumbnail->anim_surface);
         thumbnail->anim_surface = poster;
         thumbnail->texture = poster->handle;
         poster->user = thumbnail;
      }
   }
   thumbnail->anim_player       = NULL;
   thumbnail->anim_lifetime     = NULL;
   thumbnail->anim_sess         = NULL;
   thumbnail->anim              = NULL;
   thumbnail->anim_buf          = NULL;
   thumbnail->anim_dt           = NULL;
   thumbnail->anim_buf_len      = 0;
   thumbnail->anim_type         = 0;
   thumbnail->anim_read_pending = 0;
   thumbnail->anim_windowed     = 0;
   thumbnail->flags            &= ~(GFX_THUMB_FLAG_ANIM_ACTIVE
         | GFX_THUMB_FLAG_MEDIA_COMPLETED | GFX_THUMB_FLAG_MEDIA_ENDED);
}

static gfx_surface_t *gfx_thumbnail_anim_surface(void *user,
      unsigned dims, unsigned num_slots, uint32_t pixfmt);
static void gfx_thumbnail_anim_shown(void *user, gfx_surface_t *s);

/* The playback's window feed, on the thread that decodes. */
static bool gfx_thumbnail_anim_feed(void *user)
{
   return gfx_anim_preview_feed((gfx_anim_preview_t*)user);
}

/* Install an open animation stream on the thumbnail, applying the
 * frame-count and memory admission checks.  'buf' is the container
 * bytes the stream borrows: when 'xfer' is non-NULL it owns 'buf'
 * (released with data_transfer_free), otherwise 'buf' is a malloc'd
 * block this thumbnail takes over (released with free).  Ownership of
 * stream/buf/xfer transfers in every outcome; on rejection they
 * are released and the static thumbnail stays.  Returns true when the
 * animation was installed. */
static bool gfx_thumbnail_anim_install(gfx_thumbnail_t *thumbnail,
      void *stream, enum image_type_enum type,
      void *buf, size_t len, struct data_transfer *xfer, int windowed,
      const char *path)
{
   unsigned anim_w          = 0;
   unsigned anim_h          = 0;
   int num_frames           = 0;
   int loop_count           = 0;

   /* Correctness currently relies on every caller resetting the
    * thumbnail before install; make the invariant local so a future
    * second call site cannot leak or double-borrow a live decoder. */
   gfx_thumbnail_anim_close(thumbnail);

   image_transfer_anim_stream_get_info(stream, type,
         &anim_w, &anim_h, &num_frames, &loop_count);

   /* Admission charges what the playback actually pins.  A windowed
    * transfer only ever commits its head plus the sliding window, so
    * the file length is not the cost - substituting it here would
    * throw away the whole point of windowing and refuse a long video
    * that comfortably fits.  An unwindowed buffer really is resident
    * in full, so it is still charged at its length.  The pixel term is
    * unchanged either way: the decoder's reference frames and the
    * upload buffers scale with resolution, not with file size, and on
    * a large frame they dominate the footprint. */
   {
      uint64_t charge = (uint64_t)len;
      if (xfer && data_transfer_window_is_reserved(xfer))
         charge = (uint64_t)GFX_ANIM_PREVIEW_WINDOW_KEEP
                + GFX_ANIM_PREVIEW_WINDOW_AHEAD
                + GFX_ANIM_PREVIEW_WINDOW_BACK;
      /* GIF verifies two images at open and counts frames while playing. */
      if (   (num_frames < 2 && type != IMAGE_TYPE_GIF)
          || (anim_w < 1)
          || (anim_h < 1)
          || !gfx_anim_preview_admit(charge, (uint64_t)anim_w * anim_h))
         goto fail;
   }

   if (!(thumbnail->anim_lifetime = calloc(1,
               sizeof(gfx_thumbnail_anim_lifetime_t))))
      goto fail;

   /* The task hands the buffer over as the data_transfer that owns
    * it - possibly with its fill still in flight. */
   thumbnail->anim_dt = xfer;
   if (xfer && data_transfer_failed(xfer))
   {
      /* the read already ended short of the file: its unwritten tail
       * must never feed the decoders - keep the still, drop the
       * animation */
      thumbnail->anim_dt = NULL;
      free(thumbnail->anim_lifetime);
      thumbnail->anim_lifetime = NULL;
      goto fail;
   }

   thumbnail->anim            = stream;
   /* Owned here rather than patched in by the caller afterwards: the
    * pending decision below depends on it, and anim_close (first
    * thing this function does) had just zeroed it - so a caller-side
    * assignment always arrived one decision too late. */
   thumbnail->anim_windowed   = windowed ? 1 : 0;
   thumbnail->anim_buf        = buf;
   thumbnail->anim_buf_len    = len;
   thumbnail->anim_type       = (uint8_t)type;
   thumbnail->flags          |= GFX_THUMB_FLAG_ANIM_ACTIVE;

   /* The still's task can complete - and adoption run - while the
    * file's read is still in flight (the still needs only a prefix).
    * Until the read completes, hold the animation and the audio
    * preview at the static frame: the animation's demuxer captured a
    * byte wall at the walled open and must not treat it as EOF, and
    * the audio begin below hands the decoder the whole buffer.  (The
    * audio decoder can work from a prefix - see anim_audio_begin - but
    * feeding it progressively is a cross-thread change not made here.)
    * gfx_thumbnail_animate pumps the handle to completion; a fatter
    * chunk shortens the catch-up.
    *
    * ONLY for adopted prefix handles.  A windowed handle never
    * completes - done stays clear for its whole life, that is what a
    * window is - and the pump animate uses is iterate_while, which
    * declines windows by design.  Marking a window pending therefore
    * deadlocked the animation permanently: pending forced animate to
    * pump, the pump was a no-op, complete() stayed false, and animate
    * returned before ever advancing a frame - the stream sat
    * installed behind a static thumbnail forever.  That was every
    * path-based animation open (animated WEBP, APNG, and any WEBM/MP4
    * with no still stream to adopt), which is the whole file-browser
    * path.  A window needs no pending phase at all: its feeder in
    * animate keeps the committed range straddling the decoder, and
    * the head it decodes from is resident before install runs. */
   thumbnail->anim_read_pending =
         (thumbnail->anim_dt
          && !windowed
          && !data_transfer_complete(thumbnail->anim_dt)) ? 1 : 0;

   /* The shared session over the same stream / mapping: it feeds the
    * window and plays the preview audio, as the companions' panes do. */
   thumbnail->anim_sess = gfx_anim_preview_wrap(stream, type,
         thumbnail->anim_dt, (const uint8_t*)buf, len,
         windowed ? true : false, path);

   {
      gfx_surface_player_cbs_t cb;
      cb.user    = thumbnail;
      cb.surface = gfx_thumbnail_anim_surface;
      cb.shown   = gfx_thumbnail_anim_shown;
      cb.feed    = thumbnail->anim_sess ? gfx_thumbnail_anim_feed : NULL;
      cb.feed_user = thumbnail->anim_sess;
      /* frames decoded on the GPU where the stream and driver can */
      if (!(thumbnail->anim_player = gfx_surface_player_new(stream, type,
            loop_count, &thumbnail->anim_surface, &cb,
            GFX_SURFACE_PLAYER_GPU | GFX_SURFACE_PLAYER_HOLD_CANVAS)))
      {
         gfx_thumbnail_anim_close(thumbnail);
         return false;
      }
      /* Drawn no larger than the display, as a still is capped: a
       * frame larger than that is made that size before it goes up -
       * into pixels, or planes where the driver converts them - not
       * converted or uploaded whole every frame to be minified */
      gfx_surface_player_set_cap(
            (gfx_surface_player_t*)thumbnail->anim_player,
            gfx_thumbnail_downscale_cap());
   }
   if (thumbnail->anim_sess
         && ((gfx_anim_preview_t*)thumbnail->anim_sess)->seekable)
      video_player_set_seek_handler(
            ((gfx_surface_player_t*)thumbnail->anim_player)->vp,
            gfx_anim_preview_seek_step, thumbnail->anim_sess);
   return true;

fail:
   image_transfer_anim_stream_free(stream, type);
   if (xfer)
      /* cancels a fill still in flight before releasing the buffer */
      data_transfer_free(xfer);
   else
      free(buf);
   return false;
}

/* png_probe carries what the still-load task already learned about a
 * PNG from the buffer it read anyway: < 0 unknown (probe the file), 0
 * conclusively still (return without opening anything), 1 APNG (skip
 * the probe). Only consulted for IMAGE_TYPE_PNG. */
static void gfx_thumbnail_anim_open_probed(gfx_thumbnail_t *thumbnail,
      const char *path, int png_probe, bool *audio_only)
{
   gfx_anim_preview_t *p;
   settings_t *settings = config_get_ptr();
   bool hardware = !settings
      || settings->uints.video_hw_decode != VIDEO_HW_DECODE_OFF;

   gfx_thumbnail_anim_close(thumbnail);

   if (string_is_empty(path))
      return;

   /* The sliding-window progressive open, the APNG probe and the memory
    * admission live in gfx_anim_preview (shared with the desktop
    * companions' preview panes). NULL: a still, or not admitted - keep
    * the static thumbnail. */
#if defined(HAVE_MENU) && defined(HAVE_NETWORKING)
   p = menu_driver_take_http_preview(path);
   if (!p)
#endif
      p = gfx_anim_preview_open_viewer(path, png_probe, hardware, audio_only);
   if (!p)
      return;

   /* Hand the stream and the mapping to the thumbnail (install borrows
    * them exactly as before) and rebuild the session there over the
    * same objects. */
   {
      void *stream              = p->stream;
      struct data_transfer *dt  = p->dt;
      const uint8_t *base       = p->base;
      size_t blen               = p->len;
      enum image_type_enum type = p->type;
      /* Carry the session's real windowed flag into install, not a
       * hardcoded 1: gfx_anim_preview_open() sets it to whether the
       * mapping is a reservation (data_transfer_window_is_reserved).
       * Where reservation is unavailable the open degrades to a
       * whole-file read and the flag is false - install must then
       * charge the whole file to memory admission and skip the sliding-
       * window feed, or a multi-GB video is admitted as if it cost one
       * small window and the feeder chases a frontier in an already
       * fully resident buffer. */
      int windowed              = gfx_anim_preview_windowed(p) ? 1 : 0;
      p->stream = NULL;
      p->dt     = NULL;
      if (gfx_thumbnail_anim_install(thumbnail, stream, type,
               (void*)base, blen, dt, windowed, path) && p->startup_audio_probed
            && thumbnail->anim_sess)
      {
         gfx_anim_preview_t *session = (gfx_anim_preview_t*)thumbnail->anim_sess;
         session->startup_audio_probed = true;
         session->startup_audio = p->startup_audio;
         session->startup_prime_hi = p->startup_prime_hi;
         session->audio_hi = p->audio_hi;
         p->startup_audio = NULL;
      }
      gfx_anim_preview_release(p);
   }
}

/* The historical entry point, and the symbol the anim oracle in
 * samples/gfx/gfx_thumbnail_anim globalizes and drives directly: no
 * task in sight there, so no verdict to pass - probe the file, as
 * this path always has. */
static void gfx_thumbnail_anim_open(gfx_thumbnail_t *thumbnail,
      const char *path)
{
   gfx_thumbnail_anim_open_probed(thumbnail, path, -1, NULL);
}

static INLINE bool gfx_thumbnail_is_video(enum image_type_enum type)
{
   return image_type_is_movie(type);
}

/* Video containers open over a sliding window before anything else:
 * the still task reads the whole file into memory, which a
 * multi-gigabyte recording fails outright (the allocation) or turns
 * into a minute of disk reads for one frame - while the windowed
 * animation path holds a fixed few-MiB footprint at any length, and
 * its first decoded frame doubles as the still.
 *
 * Returns true when the window took and the thumbnail is now PENDING
 * on it.  A false return (not a video, admission refused, no
 * reservation support, malformed container) leaves the thumbnail
 * untouched for the caller to fall through to the historical
 * whole-file still decode, which keeps small files on exotic
 * platforms working exactly as before. */
static bool gfx_thumbnail_try_video_open(gfx_thumbnail_t *thumbnail,
      const char *path, enum image_type_enum ptype, bool *audio_only,
      bool *still_webp)
{
   if (   !gfx_thumbnail_is_video(ptype)
       && (ptype != IMAGE_TYPE_WEBP)
       && (ptype != IMAGE_TYPE_GIF))
      return false;
   /* An animated WEBP takes the same anim-first route as a video: its
    * still decode read and parsed the whole file for the first frame,
    * which the animation then decoded again from its window.  A still
    * WEBP is told apart by its first chunk (32 bytes) and keeps the
    * still task.  PNG stays on the still task: a playlist's stills are
    * PNGs, and that task supplies the APNG verdict from the bytes it
    * reads anyway, where a probe here would be an extra open per
    * thumbnail. */
   if (ptype == IMAGE_TYPE_WEBP)
   {
      int probe = gfx_anim_preview_probe(path);
      if (still_webp)
         *still_webp = probe == 0;
      if (probe != 1)
         return false;
   }

   gfx_thumbnail_anim_open_probed(thumbnail, path, -1, audio_only);
   if (!thumbnail->anim)
      return false;

   thumbnail->list_id = gfx_thumb_st.list_id;
   GFX_THUMB_STATUS_STORE(&thumbnail->status,
         GFX_THUMBNAIL_STATUS_PENDING);
   return true;
}

/* --- Uploads -------------------------------------------------------
 * A still and an animation frame both reach the GPU through the one
 * surface the thumbnail owns. Under threaded video a submit hands the
 * pixels to the video thread and the handle arrives with the release
 * on a later frame - a round trip the main thread does not wait out,
 * which matters because thumbnails are the most frequent upload the
 * menu makes, one per row while scrolling. Without the wrapper the
 * same submit uploads on the spot. */


/* --- Animation frames: the streaming surface -----------------------
 * Every frame of a playing preview goes to one persistent GPU texture
 * owned by a gfx_surface, whose slots the decoder writes into. The
 * surface updates the texture in place where the driver can, and
 * routes the update through the video thread without copying under
 * threaded video; the thumbnail only learns, on the main thread, that
 * a frame is showing and that a slot is free again. */

/* The surface's texture is what the thumbnail draws: adopt it. On
 * the first frame of a preview opened without a still decode this is
 * also what makes the thumbnail drawable and starts its fade. */
/* @s's texture shown at @turns quarter turns clockwise */
static void gfx_thumbnail_surface_shown(gfx_thumbnail_t *thumbnail,
      gfx_surface_t *s, unsigned turns, bool fade)
{
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;

   if (!s->handle)
      return;
   thumbnail->texture = s->handle;
   thumbnail->dims    = (turns & 1)
      ? VIDEO_SCALE_PACK(VIDEO_SCALE_H(s->dims), VIDEO_SCALE_W(s->dims))
      : s->dims;
   thumbnail->flags   = (uint8_t)((thumbnail->flags & ~GFX_THUMB_FLAG_TURNS)
         | ((turns & 3) << GFX_THUMB_FLAG_TURNS_SHIFT));
   /* Release-store pairs with the acquire-load in the draw path:
    * texture and dims are visible before AVAILABLE is. */
   if (GFX_THUMB_STATUS_LOAD(&thumbnail->status) ==
         GFX_THUMBNAIL_STATUS_PENDING)
   {
      if (!fade)
         thumbnail->alpha = 1.0f;
      GFX_THUMB_STATUS_STORE(&thumbnail->status,
            GFX_THUMBNAIL_STATUS_AVAILABLE);
      if (fade)
         gfx_thumbnail_init_fade(p_gfx_thumb, thumbnail);
   }
}

static void gfx_thumbnail_anim_shown(void *user, gfx_surface_t *s)
{
   gfx_thumbnail_t *thumbnail = (gfx_thumbnail_t*)user;
   gfx_thumbnail_anim_lifetime_t *life =
      (gfx_thumbnail_anim_lifetime_t*)thumbnail->anim_lifetime;
   gfx_thumbnail_surface_shown(thumbnail, s, 0, true);
   if (life && life->poster && !life->poster_dims && s->handle)
   {
      gfx_surface_free(life->poster);
      life->poster = NULL;
   }
}

/* A still's upload has landed on the video thread: the image the
 * load task decoded went to a still the thumbnail owns, which frees
 * it once taken - also when the thumbnail reset or replaced the still
 * meanwhile, which is when this never runs. */
static void gfx_thumbnail_still_release(void *user, gfx_surface_t *s,
      unsigned slot)
{
   gfx_thumbnail_t *thumbnail         = (gfx_thumbnail_t*)user;
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;

   (void)slot;
   if (!s->handle)
   {
      if (GFX_THUMB_STATUS_LOAD(&thumbnail->status)
            == GFX_THUMBNAIL_STATUS_PENDING)
      {
         GFX_THUMB_STATUS_STORE(&thumbnail->status,
               GFX_THUMBNAIL_STATUS_MISSING);
         gfx_thumbnail_init_fade(p_gfx_thumb, thumbnail);
      }
      return;
   }
   gfx_thumbnail_anim_shown(thumbnail, s);
}

static void gfx_thumbnail_live_release(void *user, gfx_surface_t *s,
      unsigned slot)
{
   gfx_thumbnail_t *thumbnail = (gfx_thumbnail_t*)user;
   (void)slot;
   if (thumbnail == gfx_thumb_live && thumbnail->anim_surface == s)
      gfx_thumbnail_surface_shown(thumbnail, s, gfx_thumb_live_turns, true);
}

/* The surface for frames of @dims in @pixfmt; a different size or
 * format replaces it, and the thumbnail waits for its first frame. */
static gfx_surface_t *gfx_thumbnail_live_surface(gfx_thumbnail_t *thumbnail,
      unsigned dims, uint32_t pixfmt)
{
   gfx_surface_t *s = (gfx_surface_t*)thumbnail->anim_surface;
   if (s && (s->dims != dims || s->pixfmt != pixfmt))
   {
      gfx_surface_free(s);
      thumbnail->anim_surface = NULL;
      thumbnail->texture      = 0;
      GFX_THUMB_STATUS_STORE(&thumbnail->status,
            GFX_THUMBNAIL_STATUS_PENDING);
      s = NULL;
   }
   if (!s && (s = gfx_surface_new(dims, 1, pixfmt, TEXTURE_FILTER_LINEAR,
               gfx_thumbnail_live_release, thumbnail)))
      thumbnail->anim_surface = s;
   return s;
}

static bool gfx_thumbnail_live_submitted(gfx_thumbnail_t *thumbnail,
      gfx_surface_t *s, enum gfx_surface_submit_result r, unsigned turns)
{
   if (r == GFX_SURFACE_SUBMIT_QUEUED)
      gfx_thumb_live_turns = turns;
   else if (r == GFX_SURFACE_SUBMIT_DONE)
      gfx_thumbnail_surface_shown(thumbnail, s, turns, true);
   return r == GFX_SURFACE_SUBMIT_DONE || r == GFX_SURFACE_SUBMIT_QUEUED;
}

void gfx_thumbnail_live_begin(gfx_thumbnail_t *thumbnail,
      gfx_thumbnail_live_end_t end, void *user)
{
   if (!thumbnail)
      return;
   gfx_thumbnail_reset(thumbnail);
   /* Another thumbnail's source ends with it. */
   if (gfx_thumb_live)
      gfx_thumbnail_reset(gfx_thumb_live);
   gfx_thumb_live      = thumbnail;
   gfx_thumb_live_end  = end;
   gfx_thumb_live_user = user;
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
}

bool gfx_thumbnail_live_planes(gfx_thumbnail_t *thumbnail,
      const uint8_t *const planes[3], const size_t strides[3],
      unsigned chroma_step, unsigned dims, unsigned yuv,
      unsigned rotation)
{
   gfx_surface_planes_t p;
   gfx_surface_t *s;
   unsigned i;
   if (!thumbnail || thumbnail != gfx_thumb_live
         || (chroma_step != 1 && chroma_step != 2)
         || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return false;
   for (i = 0; i < 3; i++)
   {
      p.planes[i]  = planes[i];
      p.strides[i] = (unsigned)strides[i];
   }
   p.chroma_step = chroma_step;
   if (!(s = gfx_thumbnail_live_surface(thumbnail, dims,
               chroma_step == 1 ? IMAGE_PIXFMT_I420 : IMAGE_PIXFMT_NV12)))
      return false;
   gfx_surface_set_yuv(s, yuv);
   /* The planes are the source's again once this returns; the turn
    * is the draw's, so the frame goes up as it came. */
   return gfx_thumbnail_live_submitted(thumbnail, s,
         gfx_surface_submit_planes(s, &p, gfx_surface_wants_rgba()),
         (rotation % 90) ? 0 : (rotation / 90) & 3);
}

bool gfx_thumbnail_live_pixels(gfx_thumbnail_t *thumbnail,
      const uint32_t *pixels, unsigned dims, size_t pitch)
{
   gfx_surface_t *s;
   unsigned w = VIDEO_SCALE_W(dims);
   unsigned h = VIDEO_SCALE_H(dims);
   unsigned y;
   if (!thumbnail || thumbnail != gfx_thumb_live || !pixels || !w || !h
         || pitch < (size_t)w * 4)
      return false;
   if (     !(s = gfx_thumbnail_live_surface(thumbnail, dims, IMAGE_PIXFMT_8888))
         || !gfx_surface_slot_writable(s, 0))
      return false;
   /* The X of XRGB is no alpha: copied in opaque. */
   for (y = 0; y < h; y++)
   {
      const uint32_t *src = (const uint32_t*)((const uint8_t*)pixels
            + (size_t)y * pitch);
      uint32_t       *dst = (uint32_t*)((uint8_t*)s->slots[0]
            + (size_t)y * s->pitch[0]);
      unsigned x;
      for (x = 0; x < w; x++)
         dst[x] = src[x] | 0xFF000000u;
   }
   return gfx_thumbnail_live_submitted(thumbnail, s,
         gfx_surface_submit(s, 0, false), 0);
}

/* Main thread, from a later frame's poll: the video thread has taken
 * the frame in @slot. The animation may have closed meanwhile, in
 * which case the surface simply keeps its last frame. */
static void gfx_thumbnail_anim_slot_release(void *user, gfx_surface_t *s,
      unsigned slot)
{
   gfx_thumbnail_t *thumbnail = (gfx_thumbnail_t*)user;
   if (gfx_surface_player_release(
         (gfx_surface_player_t*)thumbnail->anim_player, s, slot))
      return;
   gfx_thumbnail_anim_shown(thumbnail, s);
}

/* The thumbnail's surface for a @dims animation with @num_slots
 * producer slots in @pixfmt, or with none the still its images go to
 * - or, in NV12, the imported surface GPU frames go to - made on first
 * use. A surface of another shape - a different animation on a
 * thumbnail that was not reset - is replaced; its texture goes with
 * it, so it is only asked for when a frame is about to be shown. */
static gfx_surface_t *gfx_thumbnail_anim_surface(void *user,
      unsigned dims, unsigned num_slots, uint32_t pixfmt)
{
   gfx_thumbnail_t *thumbnail = (gfx_thumbnail_t*)user;
   gfx_surface_t *s           = (gfx_surface_t*)thumbnail->anim_surface;
   bool import                = !num_slots && pixfmt == IMAGE_PIXFMT_NV12;
   if (     s
         && (     (num_slots && s->dims != dims)
               || s->num_slots < num_slots
               || (!num_slots && s->num_slots)
               || (num_slots && s->pixfmt != pixfmt)
               || (s->imported ? 1 : 0) != (import ? 1 : 0)
               || (import && s->dims != dims)))
   {
      gfx_thumbnail_anim_lifetime_t *life =
         (gfx_thumbnail_anim_lifetime_t*)thumbnail->anim_lifetime;
      /* The player can request slots well before its first upload
       * completes. Keep the existing still drawable across that gap,
       * including retries with a different video surface format. */
      if (life && !life->poster && !s->num_slots && !s->imported &&
            s->handle && s->handle == thumbnail->texture && !s->inflight)
         life->poster = s;
      else
      {
         if (!life || !life->poster)
            thumbnail->texture = 0;
         gfx_surface_free(s);
      }
      s = NULL;
      thumbnail->anim_surface = NULL;
   }
   if (!s)
   {
      /* Animated thumbnails update every frame; always plain linear
       * filtering here, so no per-frame mip-map generation regardless
       * of the menu_texture_mipmapping setting. */
      if (import)
         s = gfx_surface_new_import(dims, TEXTURE_FILTER_LINEAR,
               gfx_thumbnail_anim_slot_release, thumbnail);
      else if (num_slots)
         s = gfx_surface_new(dims, num_slots, pixfmt,
               TEXTURE_FILTER_LINEAR,
               gfx_thumbnail_anim_slot_release, thumbnail);
      else if ((s = gfx_surface_new_still(gfx_display_texture_filter())))
      {
         s->release = gfx_thumbnail_still_release;
         s->user    = thumbnail;
      }
      thumbnail->anim_surface = s;
   }
   return s;
}

/* The frame guard for the adopted read inside gfx_thumbnail_animate:
 * while its bound has time left. */
static bool gfx_thumb_frame_budget(void *ud, size_t avail, size_t len)
{
   (void)avail;
   (void)len;
   return cpu_features_bound_left((const cpu_features_bound_t*)ud) > 0;
}

/* 64-bit FNV-1a; never 0 for a non-empty path, so 0 means "none". */
static uint64_t gfx_thumbnail_file_hash(const char *path, size_t *len)
{
   const char *start = path;
   uint64_t h = 0xcbf29ce484222325ULL;
   if (!path || !*path)
   {
      if (len)
         *len = 0;
      return 0;
   }
   while (*path)
      h = (h ^ (unsigned char)*path++) * 0x100000001b3ULL;
   if (len)
      *len = (size_t)(path - start);
   return h ? h : 1;
}

#if defined(__EMSCRIPTEN__) && defined(HAVE_NETWORKING)
#include "gfx_web_movie.inc"
#endif

/* Whether @thumbnail already holds @path, shown or on its way.
 *
 * Asking only the animation session left out every still - and every
 * animation the preview budget refused, which lands as a still - so
 * opening the viewer on the image the file browser was showing reset
 * the thumbnail and read and decoded the file all over again. */
bool gfx_thumbnail_has_file(const gfx_thumbnail_t *thumbnail, const char *path)
{
   const gfx_anim_preview_t *session;
   if (!thumbnail || !path || !*path)
      return false;
#ifdef HAVE_MENU_DVD
   if (thumbnail->dvd_player)
      return string_is_equal(gfx_dvd_player_path(thumbnail->dvd_player), path);
#endif
   if ((session = (const gfx_anim_preview_t*)thumbnail->anim_sess))
      return string_is_equal(session->path, path);
   if (!thumbnail->file_hash)
      return false;
   switch (GFX_THUMB_STATUS_LOAD(
         (retro_atomic_int_t*)&thumbnail->status))
   {
      case GFX_THUMBNAIL_STATUS_AVAILABLE:
         break;
      case GFX_THUMBNAIL_STATUS_PENDING:
         /* superseded: nothing will ever deliver it */
         if (thumbnail->list_id != gfx_thumb_st.list_id)
            return false;
         break;
      default:
         return false;
   }
   return thumbnail->file_hash == gfx_thumbnail_file_hash(path, NULL);
}

/* Main-thread transport command; the audio mixer applies its request
 * at a block boundary while video retains the current display slot. */
bool gfx_thumbnail_set_repeat(gfx_thumbnail_t *thumbnail, bool repeat)
{
   gfx_surface_player_t *player;
#if defined(__EMSCRIPTEN__) && defined(HAVE_NETWORKING)
   if (thumbnail && thumbnail->web_movie)
   {
      thumbnail->web_movie->repeat = repeat;
      return true;
   }
#endif
   if (!thumbnail || !(thumbnail->flags & GFX_THUMB_FLAG_ANIM_ACTIVE)
         || !(player = (gfx_surface_player_t *)thumbnail->anim_player))
      return false;
   return gfx_media_player_set_repeat(
         (gfx_anim_preview_t *)thumbnail->anim_sess, player->vp, repeat);
}

bool gfx_thumbnail_take_completed(gfx_thumbnail_t *thumbnail)
{
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (thumbnail && thumbnail->music_player)
      return gfx_music_player_take_completed((gfx_music_player_t*)thumbnail->music_player);
#endif
   if (!thumbnail || !(thumbnail->flags & GFX_THUMB_FLAG_MEDIA_COMPLETED))
      return false;
   thumbnail->flags &= ~GFX_THUMB_FLAG_MEDIA_COMPLETED;
   return true;
}

#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
void gfx_thumbnail_set_audio_level(gfx_thumbnail_t *thumbnail, unsigned percent)
{
   if (thumbnail->music_player)
      gfx_music_player_set_level((gfx_music_player_t*)thumbnail->music_player, percent);
   else if (thumbnail->anim_sess)
   {
      gfx_anim_preview_t *session = (gfx_anim_preview_t*)thumbnail->anim_sess;
      audio_mixer_voice_set_level(session->audio_voice, session->audio_serial, percent);
   }
}
#endif

bool gfx_thumbnail_set_paused(gfx_thumbnail_t *thumbnail, bool paused,
      retro_time_t current_time)
{
   gfx_surface_player_t *player;
#if defined(__EMSCRIPTEN__) && defined(HAVE_NETWORKING)
   if (thumbnail && thumbnail->web_movie)
   {
      return gfx_web_movie_command(thumbnail->web_movie, paused ? 1 : 2, 0);
   }
#endif
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (thumbnail && thumbnail->music_player)
      return gfx_music_player_pause((gfx_music_player_t*)thumbnail->music_player, paused);
#endif
   if (!thumbnail || !(thumbnail->flags & GFX_THUMB_FLAG_ANIM_ACTIVE)
         || !(player = (gfx_surface_player_t*)thumbnail->anim_player))
      return false;
   if (!paused && (thumbnail->flags & GFX_THUMB_FLAG_MEDIA_ENDED)
         && !gfx_thumbnail_seek(thumbnail, 0, current_time))
      return false;
   return gfx_media_player_set_paused((gfx_anim_preview_t*)thumbnail->anim_sess,
         player->vp, paused, !thumbnail->anim_read_pending, (int64_t)current_time);
}

bool gfx_thumbnail_get_playback_state(gfx_thumbnail_t *thumbnail,
      retro_time_t current_time, gfx_thumbnail_playback_state_t *state)
{
   gfx_anim_preview_t *session = NULL;
   gfx_surface_player_t *player = NULL;
#if defined(__EMSCRIPTEN__) && defined(HAVE_NETWORKING)
   if (thumbnail && thumbnail->web_movie)
   {
      if (!state) return false;
      *state = thumbnail->web_movie->state;
      return true;
   }
#endif
#ifdef HAVE_MENU_DVD
   if (thumbnail && thumbnail->dvd_player)
   {
      gfx_media_target_t target;
      memset(&target, 0, sizeof(target));
      gfx_dvd_player_target(thumbnail, &target);
      return target.state(target.user, current_time, state);
   }
#endif
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (thumbnail && thumbnail->music_player)
      return gfx_music_player_state((gfx_music_player_t*)thumbnail->music_player, state);
#endif
   if (thumbnail && (thumbnail->flags & GFX_THUMB_FLAG_ANIM_ACTIVE))
   {
      session = (gfx_anim_preview_t*)thumbnail->anim_sess;
      player = (gfx_surface_player_t*)thumbnail->anim_player;
   }
   return gfx_media_player_state(session, player ? player->vp : NULL,
         (int64_t)current_time, state);
}

bool gfx_thumbnail_request_audio(gfx_thumbnail_t *thumbnail, int index)
{
   return thumbnail && gfx_anim_preview_audio_set_track(
         (gfx_anim_preview_t*)thumbnail->anim_sess, index);
}

bool gfx_thumbnail_select_audio(gfx_thumbnail_t *thumbnail, int index,
      retro_time_t current_time)
{
   gfx_surface_player_t *player;
   gfx_anim_preview_t *session;
   unsigned rate = 0;
   bool s16 = false;
   bool result;
   if (!thumbnail || thumbnail->anim_read_pending
         || !(thumbnail->flags & GFX_THUMB_FLAG_ANIM_ACTIVE)
         || !(player = (gfx_surface_player_t*)thumbnail->anim_player)
         || !(session = (gfx_anim_preview_t*)thumbnail->anim_sess)) return false;
#ifdef GFX_THUMB_PREVIEW_AUDIO
   if (config_get_ptr()->bools.menu_thumbnail_preview_audio)
      audio_driver_mixer_prepare_format(&rate, &s16);
#endif
   result = gfx_media_player_select_audio(session, player->vp, index, rate,
         s16, (int64_t)current_time);
   if (result)
      thumbnail->flags &= ~(GFX_THUMB_FLAG_MEDIA_ENDED | GFX_THUMB_FLAG_MEDIA_COMPLETED);
   return result;
}

bool gfx_thumbnail_seek(gfx_thumbnail_t *thumbnail, int64_t target_us,
      retro_time_t current_time)
{
   gfx_surface_player_t *player;
   gfx_anim_preview_t *session;
   unsigned rate = 0;
   bool s16 = false;
   bool result;
#if defined(__EMSCRIPTEN__) && defined(HAVE_NETWORKING)
   if (thumbnail && thumbnail->web_movie)
   {
      return gfx_web_movie_command(thumbnail->web_movie, 3, (double)target_us / 1000000.0);
   }
#endif
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (thumbnail && thumbnail->music_player)
      return gfx_music_player_seek((gfx_music_player_t*)thumbnail->music_player, target_us);
#endif
   if (!thumbnail || thumbnail->anim_read_pending
         || !(thumbnail->flags & GFX_THUMB_FLAG_ANIM_ACTIVE)
         || !(player = (gfx_surface_player_t*)thumbnail->anim_player)
         || !(session = (gfx_anim_preview_t*)thumbnail->anim_sess)
         || !session->seekable)
      return false;
#ifdef GFX_THUMB_PREVIEW_AUDIO
   if (config_get_ptr()->bools.menu_thumbnail_preview_audio)
      audio_driver_mixer_prepare_format(&rate, &s16);
#endif
   result = gfx_media_player_seek(session, player->vp, target_us, rate, s16,
         (int64_t)current_time);
   if (result)
      thumbnail->flags &= ~(GFX_THUMB_FLAG_MEDIA_ENDED | GFX_THUMB_FLAG_MEDIA_COMPLETED);
   return result;
}

#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
/* The music visualizer's size: the menu framebuffer's under Auto. */
static unsigned gfx_thumbnail_music_dims(void)
{
   return gfx_music_visualizer_pick_dims(
         config_get_ptr()->uints.media_player_visualizer_resolution,
         disp_get_ptr()->framebuf_dims);
}
#endif

/* Retired players share frontend-wide queues across all covers. */
static void gfx_thumbnail_reap_players(void)
{
   gfx_thumbnail_anim_reap();
#ifdef HAVE_MENU_DVD
   gfx_dvd_player_reap();
#endif
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   gfx_music_player_reap();
#endif
}

/* Advances an animated thumbnail: at most one frame shown a call, once
 * its duration has elapsed. The decode runs on video_player's worker
 * where there is one, a frame ahead of the clock, and this only shows
 * frames that are ready; without one it decodes here, under a budget
 * shared by every animation in the tick.
 *
 * MUST be called on the main thread, once per frame, for every visible
 * thumbnail (menu drivers do this from their main-thread iterate step).
 * Retired players are collected by the caller. */
void gfx_thumbnail_advance(gfx_thumbnail_t *thumbnail,
      retro_time_t current_time)
{
   int64_t now = (int64_t)current_time;
   enum image_type_enum type;
#if defined(__EMSCRIPTEN__) && defined(HAVE_NETWORKING)
   if (thumbnail && thumbnail->web_movie)
   {
      gfx_web_movie_poll(thumbnail);
      return;
   }
#endif

#ifdef HAVE_MENU
   if (thumbnail && thumbnail->reader)
   {
      if (gfx_spread_animate(thumbnail->reader,now))
         gfx_thumbnail_scroll_spread(thumbnail,0);
      return;
   }
#endif
#ifdef HAVE_MENU_DVD
   if (thumbnail && thumbnail->dvd_player)
   {
      gfx_dvd_player_poll(thumbnail, now);
      return;
   }
#endif
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (thumbnail && thumbnail->music_player)
   {
      gfx_music_player_poll((gfx_music_player_t*)thumbnail->music_player,
            thumbnail, gfx_thumbnail_music_dims(), now);
      return;
   }
#endif
   if (   !thumbnail
       || !(thumbnail->flags & GFX_THUMB_FLAG_ANIM_ACTIVE)
       || (thumbnail->flags & GFX_THUMB_FLAG_MEDIA_ENDED)
       || !thumbnail->anim)
      return;
   {
      /* AVAILABLE is the normal running state.  PENDING with a stream
       * installed is the anim-first bootstrap for video files opened
       * over a window without a preceding still decode: the first
       * frame shown flips the status in anim_shown. */
      enum gfx_thumbnail_status st = (enum gfx_thumbnail_status)
            GFX_THUMB_STATUS_LOAD(&thumbnail->status);
      if (   st != GFX_THUMBNAIL_STATUS_AVAILABLE
          && st != GFX_THUMBNAIL_STATUS_PENDING)
         return;
   }

   /* No clock is read here.  The runloop samples the monotonic
    * counter once per iteration and hands it to the frame's consumers
    * (gfx_animation_update takes it the same way), so every thumbnail
    * advanced in a frame paces off one coherent "now" - and a harness
    * can drive this with synthetic time. */
   type = (enum image_type_enum)thumbnail->anim_type;

   /* Windowed playback: the shared session feeds the preview audio's
    * window from here (its own transfer, consumed by the mixer under
    * the mixer's lock).  The VIDEO window is fed by whichever thread
    * decodes, because the feed and the decoder share the demuxer's
    * cursor and bound. */
   if (thumbnail->anim_sess)
      gfx_anim_preview_audio_feed((gfx_anim_preview_t*)thumbnail->anim_sess);

   if (thumbnail->anim_read_pending)
   {
      /* The adopted file is still being read; finish it here, a small
       * time budget per vsync, holding the static frame meanwhile.
       * Playback and the audio decode only start on a complete
       * buffer, so the decoders never see the partial-read wall.  The
       * fill gets 2 ms on marks, checked between its own reads rather
       * than after a whole chunk. */
      cpu_features_bound_t budget;
      cpu_features_bound_begin(&budget, 2000);
      data_transfer_iterate_while(thumbnail->anim_dt, 0,
            gfx_thumb_frame_budget, &budget);
      if (data_transfer_failed(thumbnail->anim_dt))
      {
         /* A read that ended short of the file (I/O error, the file
          * shrank) must not feed the decoders its unwritten tail:
          * keep the still, drop the animation. */
         gfx_thumbnail_anim_close(thumbnail);
         return;
      }
      if (!data_transfer_complete(thumbnail->anim_dt))
         return;
      thumbnail->anim_read_pending = 0;
      /* The adopted stream's demuxer captured its byte wall when the
       * still opened it; lift it to the full length, or the animation
       * would treat the wall as the end of the file and loop there. */
      image_transfer_anim_stream_set_avail(thumbnail->anim, type,
            thumbnail->anim_buf_len);
      /* ...and finish the WEBM timestamp pre-scan the walled open
       * truncated, so pacing matches a fully-read open exactly. */
      image_transfer_anim_stream_complete_scan(thumbnail->anim, type,
            thumbnail->anim_buf, thumbnail->anim_buf_len);
   }

   video_player_set_threads(gfx_thumbnail_anim_threads_wanted());
   /* The last picture stays when playback ends. */
   if (gfx_media_player_poll((gfx_anim_preview_t*)thumbnail->anim_sess,
            ((gfx_surface_player_t*)thumbnail->anim_player)->vp, now)
         == VIDEO_PLAYER_ENDED)
   {
      bool completed = video_player_completed(
            ((gfx_surface_player_t*)thumbnail->anim_player)->vp);
      if (completed)
      {
         gfx_media_player_set_paused((gfx_anim_preview_t*)thumbnail->anim_sess,
               ((gfx_surface_player_t*)thumbnail->anim_player)->vp,
               true, false, now);
         thumbnail->flags |= GFX_THUMB_FLAG_MEDIA_COMPLETED | GFX_THUMB_FLAG_MEDIA_ENDED;
      }
      else
         gfx_thumbnail_anim_close(thumbnail);
   }
}

void gfx_thumbnail_animate(gfx_thumbnail_t *thumbnail,
      retro_time_t current_time)
{
   gfx_thumbnail_reap_players();
   gfx_thumbnail_advance(thumbnail, current_time);
}

void gfx_thumbnail_animate_group(gfx_thumbnail_t *first,
      gfx_thumbnail_t *second, gfx_thumbnail_t *third,
      retro_time_t current_time)
{
   gfx_thumbnail_animate(first, current_time);
   if (second)
      gfx_thumbnail_advance(second, current_time);
   if (third)
      gfx_thumbnail_advance(third, current_time);
}

/* The caller always owns the image descriptor. Queued uploads take
 * its pixels, immediate uploads borrow them for the duration of the call. */
enum gfx_still_ownership
{
   GFX_STILL_TAKE_TAG,
   GFX_STILL_BORROW_TAG,
   GFX_STILL_IMMEDIATE
};

/* Only individual image tasks can lend a video stream. png_probe is
 * the animated PNG verdict, or -1 when the decoder did not probe. */
static void gfx_thumbnail_still_landed(retro_task_t *task,
      struct texture_image *img, gfx_thumbnail_tag_t *thumbnail_tag,
      int png_probe, enum gfx_still_ownership ownership)
{
   bool immediate = ownership == GFX_STILL_IMMEDIATE;
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;
   struct texture_image *src          = NULL;
   bool fade_enabled                  = false;

   /* Sanity check */
   if (!thumbnail_tag || !thumbnail_tag->thumbnail)
      goto end;

   /* Ensure that we are operating on the correct
    * thumbnail... */
   if (thumbnail_tag->list_id != p_gfx_thumb->list_id)
      goto end;

   /* An explicit music open supersedes a pending browser cover. */
   if (thumbnail_tag->thumbnail->music_player)
      goto end;

   /* Only process image if we are waiting for it */
   if (GFX_THUMB_STATUS_LOAD(&thumbnail_tag->thumbnail->status) != GFX_THUMBNAIL_STATUS_PENDING)
      goto end;

   /* Sanity check: if thumbnail already has a texture,
    * we're in some kind of weird error state - in this
    * case, the best course of action is to just reset
    * the thumbnail... */
   if (thumbnail_tag->thumbnail->texture)
      gfx_thumbnail_reset(thumbnail_tag->thumbnail);

   /* The image: the task's, or the parked one the request found */
   if (thumbnail_tag->parked)
      src = &thumbnail_tag->parked->img;
   else
      src = img;

   /* Check we have a valid image */
   if (!src || (src->width < 1) || (src->height < 1))
   {
      GFX_THUMB_STATUS_STORE(&thumbnail_tag->thumbnail->status,
            GFX_THUMBNAIL_STATUS_MISSING);
      fade_enabled = true;
      goto end;
   }

   /* Parked: kept decoded for the requests that show it, which
    * upload from it. The thumbnail asks again from UNKNOWN. */
   if (     !immediate && thumbnail_tag->park
         && img && img->pixels && !img->compressed
         && gfx_thumbnail_park_image(thumbnail_tag, img))
   {
      GFX_THUMB_STATUS_STORE(&thumbnail_tag->thumbnail->status,
            GFX_THUMBNAIL_STATUS_UNKNOWN);
      thumbnail_tag->thumbnail = NULL;
      return;
   }

   /* The still goes to a surface the thumbnail owns, which takes the
    * image: under threaded video the status stays PENDING until the
    * release installs the texture and starts the fade; without it the
    * submit uploads here and now. The animation below is opened either
    * way, and its first frame replaces the still if it arrives first.
    * A driver that stopped sampling what was decoded (a reinit since)
    * gets the image narrowed, or for half floats no still at all, and
    * the animation brings the picture. */
   {
      gfx_thumbnail_parked_t *p = thumbnail_tag->parked;
      gfx_surface_t *s = VIDEO_SCALE_FITS(src->width, src->height)
         ? gfx_thumbnail_anim_surface(thumbnail_tag->thumbnail, 0, 0, 0)
         : NULL;
      /* Dimensions now, so layout does not wait for the handle. */
      unsigned dims    = VIDEO_SCALE_PACK(src->width, src->height);
      bool up          = false;

      /* A parked image is lent to the upload and stays parked; one
       * the surface will not take is dropped, and the thumbnail has
       * nothing to show, as below. */
      if (s && p)
      {
         p->inflight++;
         if (!(up = gfx_surface_submit_image_borrowed(s, &p->img, p,
                     gfx_thumbnail_parked_done)))
         {
            p->inflight--;
            gfx_thumbnail_parked_drop(p);
         }
      }
      else if (s)
         up = immediate ? gfx_surface_submit_image_now_borrowed(s, img)
                        : gfx_surface_take_image(s, img);

      if (up)
      {
         thumbnail_tag->thumbnail->dims = dims;
         if (!s->inflight)
            gfx_thumbnail_surface_shown(thumbnail_tag->thumbnail, s, 0, !immediate);
         goto open_anim;
      }
      if (s)
         img = NULL;    /* the owning submit has already consumed it */
      /* No surface, or the driver refused the upload: the thumbnail
       * has nothing to show, and the fade below reports that. */
      GFX_THUMB_STATUS_STORE(&thumbnail_tag->thumbnail->status,
            GFX_THUMBNAIL_STATUS_MISSING);
      fade_enabled = true;
   }

open_anim:

   /* If the file is an animation, open a streaming decoder for it;
    * frames are advanced by gfx_thumbnail_animate() while the
    * entry is on-screen. On failure the static image just uploaded
    * remains as-is.
    *
    * For WEBM/MP4 the load task's still-frame decode already opened,
    * pre-scanned, and advanced a stream past the first displayed
    * frame; adopt it - together with the nbio handle whose buffer it
    * borrows - instead of re-reading the file from disk and repeating
    * the open on this (the main) thread.  The animation then resumes
    * at the second displayed frame, which the static texture just
    * uploaded precedes.  The path-based open remains for animated
    * WEBP and any load where no stream was held. */
   if (thumbnail_tag->path && !thumbnail_tag->still_webp)
   {
      void *vstream               = NULL;
      struct data_transfer *vxfer = NULL;
      void *vbuf                  = NULL;
      size_t vlen                 = 0;
      enum image_type_enum vtype  = IMAGE_TYPE_NONE;

      if (task_image_detach_video_stream(task, &vstream, &vtype,
            &vxfer, &vbuf, &vlen))
         gfx_thumbnail_anim_install(thumbnail_tag->thumbnail,
               vstream, vtype, vbuf, vlen, vxfer, 0,
               thumbnail_tag->path);
      else
         /* Everything without a stream to hand over opens by path.
          * For the video types adoption is the fast route because the
          * still decode had to build the demuxer stream anyway, so
          * handing it over saves a second open and a pre-scan.
          *
          * APNG deliberately stays on this branch: decoding a still
          * PNG needs no animation stream at all (rpng ignores
          * acTL/fcTL/fdAT as unknown ancillary chunks and decodes the
          * default image), so making PNG adoptable would mean opening
          * an APNG stream during every still decode purely so the rare
          * animated one could inherit it - a cost on the hot path for
          * a benefit that is one file open and a chunk walk.  The
          * open-by-path route is windowed, so an animated PNG already
          * streams over a sliding window rather than a whole-file
          * read; adoption would not change its footprint.
          *
          * The chunk walk itself, though, IS worth inheriting: the
          * task read the whole file, so ask it whether the PNG was
          * animated instead of re-opening the file here (on the main
          * thread) to read a 4 KiB prefix that answers the same
          * question.  Inconclusive (< 0: not a PNG task, adopted
          * transfer, decode path without the buffer) falls back to
          * the probe inside the open, exactly as before. */
         gfx_thumbnail_anim_open_probed(thumbnail_tag->thumbnail,
               thumbnail_tag->path, png_probe, NULL);
   }

end:
   /* Clean up */
   if (thumbnail_tag)
   {
      /* Trigger 'fade in' animation, if required */
      if (fade_enabled)
         gfx_thumbnail_init_fade(p_gfx_thumb,
               thumbnail_tag->thumbnail);

      if (ownership == GFX_STILL_TAKE_TAG)
         gfx_thumbnail_release_tag(thumbnail_tag);
   }
}

static void gfx_thumbnail_handle_upload(
      retro_task_t *task, void *task_data, void *user_data, const char *err)
{
   (void)err;
   gfx_thumbnail_still_landed(task, (struct texture_image*)task_data,
         (gfx_thumbnail_tag_t*)user_data, task_image_png_probe(task),
         GFX_STILL_TAKE_TAG);
}

static void gfx_thumbnail_set_landed(struct texture_image *img,
      int png_probe, void *item_ud)
{
   gfx_thumbnail_still_landed(NULL, img,
         (gfx_thumbnail_tag_t*)item_ud, png_probe, GFX_STILL_TAKE_TAG);
}

/* How many stills a set takes: the cores the decode can use, where
 * the task queue runs on a thread of its own. One is no set at all. */
static unsigned gfx_thumbnail_set_width(void)
{
   static unsigned cores;
   if (!task_queue_is_threaded())
      return 1;
   if (!cores)
   {
      cores = cpu_features_get_core_amount();
      if (cores > GFX_THUMB_SET_MAX)
         cores = GFX_THUMB_SET_MAX;
      if (!cores)
         cores = 1;
   }
   return cores;
}

/* A request for a parked still lands it from the slot, uploaded now
 * as a decode coming back would be, the image staying parked for the
 * next request. One parked under other decode settings, or for a
 * driver wanting the other channel order, is dropped and the still
 * decoded again. False when nothing matched. */
static bool gfx_thumbnail_unpark(gfx_thumbnail_t *thumbnail,
      const char *path, unsigned upscale_threshold)
{
   unsigned i;
   if (!gfx_thumb_parked_n || gfx_thumb_parking)
      return false;
   for (i = 0; i < GFX_THUMB_PARKED_MAX; i++)
   {
      gfx_thumbnail_tag_t tag;
      gfx_thumbnail_parked_t *p = &gfx_thumb_parked[i];
      if (    !GFX_THUMB_PARKED_LIVE(p)
            || !string_is_equal(p->owner->path, path))
         continue;
      if (     p->img.supports_rgba    != gfx_thumbnail_use_rgba()
            || p->owner->upscale_threshold != upscale_threshold
            || p->downscale_cap        != gfx_thumbnail_downscale_cap())
      {
         gfx_thumbnail_parked_drop(p);
         return false;
      }
      /* Only the pixels can outlive this call. Use the caller's path
       * since a refused upload may evict the cache entry mid-call. */
      tag.thumbnail         = thumbnail;
      tag.list_id           = gfx_thumb_st.list_id;
      tag.parked            = p;
      tag.park              = false;
      tag.still_webp        = p->owner->still_webp;
      tag.path              = path;
      tag.upscale_threshold = upscale_threshold;
      thumbnail->list_id    = tag.list_id;
      GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
      gfx_thumbnail_still_landed(NULL, NULL, &tag, -1, GFX_STILL_BORROW_TAG);
      return true;
   }
   return false;
}

/* A successful push transfers the tag to the callback, which may
 * already have run by the time the push returns. */
static bool gfx_thumbnail_push_single(gfx_thumbnail_tag_t *tag)
{
   if (task_push_image_load_ex(tag->path,
            GFX_THUMBNAIL_LOAD_FLAGS | TASK_IMAGE_LOAD_BORROW_PATHS
               | TASK_IMAGE_LOAD_BORROW_IMAGES,
            tag->upscale_threshold, gfx_thumbnail_downscale_cap(),
            gfx_thumbnail_handle_upload, tag))
      return true;

   free(tag);
   return false;
}

static gfx_thumbnail_tag_t *gfx_thumbnail_group_tag(const char *path,
      size_t len, unsigned width)
{
   gfx_thumbnail_tag_t *first = gfx_thumb_group;
   gfx_thumbnail_tag_t *tag;
   size_t bytes, stride;
   unsigned count;

   /* Parked images keep their own paths beyond the current batch. */
   if (gfx_thumb_parking || gfx_thumb_pending_n < 2 || len >= 1024)
      return gfx_thumbnail_new_tag(path, len, sizeof(*tag), 0);

   /* Tags grow forward and paths backward. Shorter paths leave room
    * for more tags without moving earlier strings or reserving slots. */
   bytes = len + 1;
   stride = sizeof(*tag) + bytes;
   if (first)
   {
      char *end = (char*)first[first->refs - 1].path;
      tag = first + first->refs;
      if ((size_t)(end - (char*)tag) >= stride)
      {
         tag->index = first->refs++;
         memcpy(end - bytes, path, bytes);
         tag->path = end - bytes;
         return tag;
      }
   }

   /* Estimate from the current path and frame, bounded to 1 KiB.
    * Put the first path at the end of the allocation. */
   count = MIN(width, gfx_thumb_pending_n);
   count = MIN(count, (unsigned)(1024 / stride));
   count = MIN(count, GFX_THUMB_PENDING_MAX - gfx_thumb_pending_n);
   if (count < 2 || !(tag = gfx_thumbnail_new_tag(path, len,
            count * stride - bytes, 0)))
      return gfx_thumbnail_new_tag(path, len, sizeof(*tag), 0);
   gfx_thumb_group = tag;
   return tag;
}

void gfx_thumbnail_flush_requests(void)
{
   unsigned width, cap, i = 0, n = gfx_thumb_pending_n;
   gfx_thumbnail_anim_reap();
   /* Parked stills are for the content's close; once it is closed
    * whatever was not taken back goes. */
   if (     gfx_thumb_parked_n
         && !runloop_is_content_switching()
         && !runloop_content_loaded())
      gfx_thumbnail_parked_free();
   if (!n)
      return;
   gfx_thumb_group = NULL;
   gfx_thumb_pending_n = 0;
   width               = gfx_thumbnail_set_width();
   cap                 = gfx_thumbnail_downscale_cap();
   while (i < n)
   {
      const char *paths[GFX_THUMB_SET_MAX];
      gfx_thumbnail_tag_t *first = (gfx_thumbnail_tag_t*)gfx_thumb_pending[i];
      unsigned j, count          = n - i;
      bool queued;
      if (count > width)
         count = width;
      /* Collect paths while finding the end of this threshold group. */
      for (j = 1; j < count; j++)
      {
         const gfx_thumbnail_tag_t *next =
               (const gfx_thumbnail_tag_t*)gfx_thumb_pending[i + j];
         if (next->upscale_threshold != first->upscale_threshold)
            break;
         paths[j] = next->path;
      }
      count = j;
      if (count == 1)
         queued = task_push_image_load_ex(first->path,
               GFX_THUMBNAIL_LOAD_FLAGS | TASK_IMAGE_LOAD_BORROW_PATHS
                  | TASK_IMAGE_LOAD_BORROW_IMAGES,
               first->upscale_threshold, cap,
               gfx_thumbnail_handle_upload, first);
      else
      {
         /* Each tag owns its path through gfx_thumbnail_set_landed. */
         paths[0] = first->path;
         queued = task_push_image_load_set(paths, &gfx_thumb_pending[i], count,
               GFX_THUMBNAIL_LOAD_FLAGS | TASK_IMAGE_LOAD_BORROW_PATHS
                  | TASK_IMAGE_LOAD_BORROW_IMAGES,
               first->upscale_threshold, cap,
               gfx_thumbnail_set_landed, first->list_id);
      }
      /* Nothing will come back for these: they land empty now */
      if (!queued)
         for (j = 0; j < count; j++)
            gfx_thumbnail_still_landed(NULL, NULL,
                  (gfx_thumbnail_tag_t*)gfx_thumb_pending[i + j], -1,
                  GFX_STILL_TAKE_TAG);
      i += count;
   }
}

#if defined(HAVE_MENU) || defined(HAVE_RAVI)
static void gfx_file_poster_load(retro_task_t *task);
#endif
static void gfx_thumbnail_folder_scan(retro_task_t *task);
static void gfx_thumbnail_poster_done(retro_task_t *task,
      void *data, void *userdata, const char *err);

/* Core interface */

/* When called, prevents the handling of any pending
 * thumbnail load requests
 * >> **MUST** be called before deleting any gfx_thumbnail_t
 *    objects passed to gfx_thumbnail_request() or
 *    gfx_thumbnail_process_stream(), otherwise
 *    heap-use-after-free errors *will* occur */
/* Predicate for the sweep below.  Always returns false so that
 * task_queue_find visits every task rather than stopping at the first
 * match - the cancellation is the side effect.  Only sets a flag, so it
 * is safe to call while the queue holds its own lock: task_set_flags
 * takes the property lock and nothing else. */
static bool gfx_thumbnail_cancel_finder(retro_task_t *task, void *userdata)
{
   uint64_t             *current_id = (uint64_t*)userdata;
   gfx_thumbnail_tag_t  *tag;

   uint64_t              set_tag;

   /* A set of thumbnails carries the generation it was asked under */
   if (task_image_set_tag(task, &set_tag))
   {
      if (set_tag != *current_id)
         task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
      return false;
   }
   /* Uploads, tile posters and folder scans carry thumbnail tags.
    * Other image tasks can have unrelated user data. */
   if (!task || (task->callback != gfx_thumbnail_handle_upload
#if defined(HAVE_MENU) || defined(HAVE_RAVI)
         && task->handler != gfx_file_poster_load
#endif
         && task->handler != gfx_thumbnail_folder_scan
         && task->callback != gfx_thumbnail_poster_done))
      return false;
   if (!(tag = (gfx_thumbnail_tag_t*)task->user_data))
      return false;
   /* Belongs to the selection we just moved to - leave it alone. */
   if (tag->list_id == *current_id)
      return false;

   task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
   return false;
}

/* When called, prevents the handling of any pending
 * thumbnail load requests */
void gfx_thumbnail_cancel_pending_requests(void)
{
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;
   task_finder_data_t     find_data;

   p_gfx_thumb->list_id++;

   /* Stills not yet sent are simply not sent; their thumbnails are
    * PENDING under the old generation, which is what
    * gfx_thumbnail_reset_if_orphaned looks for. */
   gfx_thumb_group = NULL;
   while (gfx_thumb_pending_n)
      gfx_thumbnail_release_tag((gfx_thumbnail_tag_t*)
            gfx_thumb_pending[--gfx_thumb_pending_n]);

   /* Bumping the generation only makes the *results* unwanted; the
    * decodes themselves kept running to completion and were then thrown
    * away.  That is affordable for menu icons and ruinous for a
    * directory of large images: scrolling through one issues a load per
    * entry, none of them stop, and they pile up holding both a file
    * buffer and a full-resolution surface each while sharing the CPU,
    * so the one thumbnail the user is actually looking at arrives tens
    * of seconds late or not at all.
    *
    * Cancel them here instead.  task_file_load_handler already checks
    * RETRO_TASK_FLG_CANCELLED every tick and finishes the task when it
    * is set, so the queue runs cleanup and releases both buffers on the
    * next pass; nothing else is needed to make this take effect. */
   find_data.func     = gfx_thumbnail_cancel_finder;
   find_data.userdata = &p_gfx_thumb->list_id;
   task_queue_find(&find_data);
}

/* Requests loading of the specified thumbnail
 * - If operation fails, 'thumbnail->status' will be set to
 *   GFX_THUMBNAIL_STATUS_MISSING
 * - If operation is successful, 'thumbnail->status' will be
 *   set to GFX_THUMBNAIL_STATUS_PENDING
 * 'thumbnail' will be populated with texture info/metadata
 * once the image load is complete
 * NOTE 1: Must be called *after* gfx_thumbnail_set_system()
 *         and gfx_thumbnail_set_content*()
 * NOTE 2: 'playlist' and 'idx' are only required here for
 *         on-demand thumbnail download support
 *         (an annoyance...) */
/* The cap to hand task_push_image_load for a thumbnail, or any image
 * drawn no larger than the display (a menu wallpaper): the display's
 * longest side.
 *
 * The sidebar thumbnail and the fullscreen view share one texture -
 * pressing the fullscreen key only raises a flag and fades alpha, it
 * never re-requests the image - so a single size has to serve both.
 * The display is that size: the fullscreen view can never be drawn
 * larger than the panel, so it is unaffected, and the sidebar
 * downsamples from it on the GPU for free.
 *
 * Falls back to 0 (no cap, previous behaviour) when the viewport is
 * not known yet, rather than guessing a size the display might
 * exceed and softening the fullscreen view. */
unsigned gfx_thumbnail_downscale_cap(void)
{
   struct video_viewport vp;
   unsigned cap  = 0;
   unsigned dims = 0;
   char desc[64];

   desc[0] = '\0';

   /* Prefer the display's own size over the current window: a
    * thumbnail is cached for as long as the entry stays selected, so
    * a cap taken from a small window would leave the texture
    * undersized after the window grows - and nothing re-requests it,
    * since going fullscreen only raises a flag.  Sizing to the
    * display costs nothing while windowed (the extra texels are
    * simply downsampled) and keeps the fullscreen view sharp at any
    * window size the display can reach. */
   if (     video_driver_get_video_output_size(&dims, desc, sizeof(desc))
         && (VIDEO_SCALE_W(dims) > 0) && (VIDEO_SCALE_H(dims) > 0))
      cap = (VIDEO_SCALE_W(dims) > VIDEO_SCALE_H(dims))
         ? VIDEO_SCALE_W(dims) : VIDEO_SCALE_H(dims);

   /* The display size is not always available - it depends on the
    * driver and display server - so fall back to the viewport, and
    * take the larger of the two when both are known rather than
    * assuming either bounds the other. */
   vp.dims   = 0;

   if (     video_driver_get_viewport_info(&vp)
         && (VIDEO_SCALE_W(vp.dims) > 0) && (VIDEO_SCALE_H(vp.dims) > 0))
   {
      unsigned vp_w = VIDEO_SCALE_W(vp.dims);
      unsigned vp_h = VIDEO_SCALE_H(vp.dims);
      unsigned v    = (vp_w > vp_h) ? vp_w : vp_h;

      if (v > cap)
         cap = v;
   }

   return cap;
}

/* A generated name remains useful for downloads even on a local miss.
 * Stored matches and media paths have not been checked by local lookup. */
enum gfx_thumbnail_lookup
{
   GFX_THUMB_PATH_UNCHECKED,
   GFX_THUMB_PATH_FOUND,
   GFX_THUMB_PATH_MISSING
};

/* Borrow the selected path until the next update. Only local probes
 * change the optional lookup status from UNCHECKED. */
static const char *gfx_thumbnail_update_path_values(
      gfx_thumbnail_path_data_t *path_data,
      enum gfx_thumbnail_id thumbnail_id,
      const gfx_thumbnail_dir_config_t *cfg, const settings_t *settings,
      enum gfx_thumbnail_lookup *lookup);

#ifdef HAVE_OZONE
static void gfx_thumbnail_load_initial_file(const char *path,
      gfx_thumbnail_t *thumbnail, unsigned upscale_threshold,
      unsigned *downscale_cap, struct image_png_batch *batch)
{
   enum image_type_enum type;
   struct texture_image img = {0};
   gfx_thumbnail_tag_t tag = {0};
   image_texture_request_t req;
   int png_probe = -1;

   type = image_texture_get_type(path);
   if (type != IMAGE_TYPE_PNG && type != IMAGE_TYPE_JPEG)
      return;
   gfx_surface_image_request(&req, gfx_thumbnail_use_rgba(), GFX_SURFACE_REQ_HDR);
   req.jpeg_thumbnail = true;
   if (*downscale_cap == UINT_MAX)
      *downscale_cap = gfx_thumbnail_downscale_cap();
   if (!image_texture_load_request_sink_batch(batch, &img, path, &req, NULL, NULL,
            &png_probe, *downscale_cap, &image_texture_downscale_sink))
   {
      image_texture_free(&img);
      return;
   }
   image_texture_scale(&img, upscale_threshold, *downscale_cap);
   tag.thumbnail = thumbnail;
   tag.list_id = gfx_thumb_st.list_id;
   tag.path = path;
   thumbnail->list_id = tag.list_id;
   thumbnail->file_hash = gfx_thumbnail_file_hash(path, NULL);
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
   gfx_thumbnail_still_landed(NULL, &img, &tag, png_probe, GFX_STILL_IMMEDIATE);
   image_texture_free(&img);
}

static void gfx_thumbnail_load_initial_cover(gfx_thumbnail_path_data_t *path_data,
      playlist_t *playlist, size_t idx, gfx_thumbnail_t *thumbnail,
      gfx_thumbnail_cover_batch_t *batch)
{
   const settings_t *settings;
   const char *path = NULL;
   enum gfx_thumbnail_lookup lookup = GFX_THUMB_PATH_UNCHECKED;

   if (!gfx_thumbnail_set_content_playlist(path_data, playlist, idx))
      return;
   settings = config_get_ptr();
   path = gfx_thumbnail_update_path_values(path_data, GFX_THUMBNAIL_RIGHT,
         NULL, settings, &lookup);
   /* A local miss already ruled out this file. Archive members can
    * still be opened even when the filesystem cannot stat them. */
   if (!path)
      return;
   if (lookup == GFX_THUMB_PATH_MISSING && !path_contains_compressed_file(path))
   {
      /* Leave the stream timer in charge of on-demand downloads.
       * Otherwise finish the miss now so this frame does not probe twice. */
      if (!batch->network_on_demand)
      {
         gfx_thumbnail_reset(thumbnail);
         GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);
         gfx_thumbnail_init_fade(&gfx_thumb_st, thumbnail);
      }
      return;
   }
   gfx_thumbnail_load_initial_file(path, thumbnail, batch->upscale_threshold,
         &batch->downscale_cap, batch->png_batch);
}

void gfx_thumbnail_request_cover_file(gfx_thumbnail_cover_batch_t *batch,
      const char *path, gfx_thumbnail_t *thumbnail)
{
   if (!batch->load_now)
   {
      gfx_thumbnail_request_file(path, thumbnail, batch->upscale_threshold);
      return;
   }

   /* A missing or unreadable local override can fall through to the next
    * candidate before the first draw, without queuing a duplicate decode. */
   if (path_is_valid(path))
      gfx_thumbnail_load_initial_file(path, thumbnail,
            batch->upscale_threshold, &batch->downscale_cap, batch->png_batch);
   if (GFX_THUMB_STATUS_LOAD(&thumbnail->status) == GFX_THUMBNAIL_STATUS_UNKNOWN)
      GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);
}

void gfx_thumbnail_cover_batch_init(gfx_thumbnail_cover_batch_t *batch,
      gfx_thumbnail_path_data_t *paths, playlist_t *playlist,
      retro_time_t frame_time, bool initial)
{
   const settings_t *settings = config_get_ptr();
   /* One cleanup pass for the entire visible and prefetched range. */
   gfx_thumbnail_reap_players();
   batch->png_batch = NULL;
   batch->paths = paths;
   batch->playlist = playlist;
   batch->anim = anim_get_ptr();
   batch->frame_time = frame_time;
   batch->upscale_threshold = settings->uints.gfx_thumbnail_upscale_threshold;
   batch->downscale_cap = UINT_MAX;
   batch->network_on_demand = settings->bools.network_on_demand_thumbnails;
   batch->initial = initial;
   batch->load_now = false;

   /* Keep decoding off a running core's frame when a worker can do it. */
   if (initial)
   {
      uint32_t flags = runloop_state_get_ptr()->flags;
      batch->load_now = settings->bools.menu_pause_libretro
            || !(flags & RUNLOOP_FLAG_CORE_RUNNING)
            || (flags & RUNLOOP_FLAG_PAUSED)
            || !task_queue_is_threaded();
   }
}

void gfx_thumbnail_process_cover(gfx_thumbnail_cover_batch_t *batch,
      size_t idx, gfx_thumbnail_t *thumbnail, bool visible)
{
   if (batch->initial && GFX_THUMB_STATUS_LOAD(&thumbnail->status)
         == GFX_THUMBNAIL_STATUS_UNKNOWN)
   {
      /* Start local streams immediately without advancing downloads. */
      if (!batch->network_on_demand)
         thumbnail->delay_timer = gfx_thumb_st.stream_delay;
      if (visible && batch->load_now)
         gfx_thumbnail_load_initial_cover(batch->paths, batch->playlist,
               idx, thumbnail, batch);
   }
   gfx_thumbnail_process_stream(batch->paths, batch->anim, GFX_THUMBNAIL_RIGHT,
         batch->playlist, idx, thumbnail, true, batch->upscale_threshold,
         batch->network_on_demand);
   gfx_thumbnail_advance(thumbnail, batch->frame_time);
}
#endif

#ifdef HAVE_MENU
static void gfx_thumbnail_open_document(gfx_thumbnail_t *thumbnail,const char *path);
#endif

void gfx_thumbnail_request(
      gfx_thumbnail_path_data_t *path_data,
      enum gfx_thumbnail_id thumbnail_id,
      playlist_t *playlist,
      size_t idx,
      gfx_thumbnail_t *thumbnail,
      unsigned gfx_thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;
   enum gfx_thumbnail_lookup lookup = GFX_THUMB_PATH_UNCHECKED;
   const char *thumbnail_path = NULL;

   if (!path_data || !thumbnail)
      return;

   /* Reset thumbnail, then set 'missing' status by default
    * (saves a number of checks later) */
   gfx_thumbnail_reset(thumbnail);
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);

   thumbnail_path = gfx_thumbnail_update_path_values(path_data, thumbnail_id,
         NULL, config_get_ptr(), &lookup);
   if (!thumbnail_path)
      goto end;

   if (   lookup == GFX_THUMB_PATH_FOUND
       || path_contains_compressed_file(thumbnail_path)
       || (lookup == GFX_THUMB_PATH_UNCHECKED && path_is_valid(thumbnail_path)))
   {
      gfx_thumbnail_tag_t *thumbnail_tag;
      enum image_type_enum type;
      unsigned width;
      bool still_webp = false;
      size_t path_len;

      thumbnail->file_hash = gfx_thumbnail_file_hash(
            thumbnail_path, &path_len);
      type = image_texture_get_type_len(thumbnail_path, path_len);

#ifdef HAVE_MENU
      if (type == IMAGE_TYPE_PDF)
      {
         gfx_thumbnail_open_document(thumbnail, thumbnail_path);
         goto end;
      }
#endif

      /* A WebM or MP4 that serves as its own thumbnail takes
       * the sliding window rather than the whole-file still
       * decode; see gfx_thumbnail_try_video_open. */
      if (gfx_thumbnail_try_video_open(thumbnail, thumbnail_path, type,
               NULL, &still_webp))
         goto end;

      if (gfx_thumbnail_unpark(thumbnail, thumbnail_path,
               gfx_thumbnail_upscale_threshold))
         goto end;

      /* Only a single-image task can pass its video decoder on to
       * the thumbnail. Flush a full frame before starting a new group. */
      width = gfx_thumbnail_is_video(type) ? 1 : gfx_thumbnail_set_width();
      if (width > 1 && gfx_thumb_pending_n == GFX_THUMB_PENDING_MAX)
         gfx_thumbnail_flush_requests();
      thumbnail_tag = width > 1
            ? gfx_thumbnail_group_tag(thumbnail_path, path_len, width)
            : gfx_thumbnail_new_tag(thumbnail_path, path_len, sizeof(*thumbnail_tag), 0);
      if (!thumbnail_tag)
         goto end;

      /* Configure user data */
      thumbnail_tag->thumbnail = thumbnail;
      thumbnail_tag->list_id   = p_gfx_thumb->list_id;
      thumbnail_tag->park      = gfx_thumb_parking;
      thumbnail_tag->parked    = NULL;
      thumbnail_tag->still_webp = still_webp;
      thumbnail_tag->upscale_threshold = gfx_thumbnail_upscale_threshold;
      if (width > 1)
         gfx_thumb_pending[gfx_thumb_pending_n++] = thumbnail_tag;
      if (width > 1 || gfx_thumbnail_push_single(thumbnail_tag))
      {
         /* A synchronous callback may already have released the tag. */
         thumbnail->list_id = p_gfx_thumb->list_id;
         GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
      }
   }
#ifdef HAVE_NETWORKING
   /* Handle on demand thumbnail downloads */
   else if (network_on_demand_thumbnails)
   {
      enum playlist_thumbnail_name_flags curr_flag;
      bool playlist_use_filename = config_get_ptr()->bools.playlist_use_filename;
      /* The task finder coalesces pending requests by playlist and row.
       * Remembering a bare filename here also suppressed unrelated systems
       * and retries after a server pause. */
      if (!playlist || !*path_data->system)
         goto end;

      /* Since task_push_pl_entry_download will shift the flag, do not attempt if it is already
       * at second to last option. */
      curr_flag = playlist_get_curr_thumbnail_name_flag(playlist,idx);
      if (   curr_flag & PLAYLIST_THUMBNAIL_FLAG_NONE
          || curr_flag & PLAYLIST_THUMBNAIL_FLAG_SHORT_NAME)
         goto end;
      /* Do not try to fetch full names here, if it is not explicitly wanted */
      if (   !playlist_use_filename
          && !playlist_thumbnail_match_with_filename(playlist)
          && curr_flag == PLAYLIST_THUMBNAIL_FLAG_INVALID)
           playlist_update_thumbnail_name_flag(playlist, idx, PLAYLIST_THUMBNAIL_FLAG_FULL_NAME);

      /* One task covers the enabled artwork types for this entry. */
      task_push_pl_entry_thumbnail_download(path_data->system, playlist,
            (unsigned)idx, false, true);
   }
#endif

end:
   /* Trigger 'fade in' animation, if required */
   if (GFX_THUMB_STATUS_LOAD(&thumbnail->status) != GFX_THUMBNAIL_STATUS_PENDING)
      gfx_thumbnail_init_fade(p_gfx_thumb,
            thumbnail);
}

/* Requests loading of a specific thumbnail image file
 * (may be used, for example, to load savestate images)
 * - If operation fails, 'thumbnail->status' will be set to
 *   MUI_THUMBNAIL_STATUS_MISSING
 * - If operation is successful, 'thumbnail->status' will be
 *   set to MUI_THUMBNAIL_STATUS_PENDING
 * 'thumbnail' will be populated with texture info/metadata
 * once the image load is complete */
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
bool gfx_thumbnail_request_music_file(const char *path, gfx_thumbnail_t *thumbnail)
{
   gfx_music_player_t *player;
   if (!thumbnail || !(player = gfx_music_player_new(path))) return false;
   gfx_thumbnail_reset(thumbnail);
   thumbnail->music_player = player;
   thumbnail->file_hash = gfx_thumbnail_file_hash(path, NULL);
   thumbnail->dims = gfx_thumbnail_music_dims();
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
   gfx_music_player_poll(player, thumbnail, thumbnail->dims, 0);
   return true;
}
#endif

/* What gfx_thumbnail_request_file() leaves for a file that is not
 * there, for a caller that already knows: reset, status missing */
void gfx_thumbnail_set_missing(gfx_thumbnail_t *thumbnail)
{
   if (!thumbnail)
      return;
   gfx_thumbnail_reset(thumbnail);
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);
}

#if defined(HAVE_MENU) || defined(HAVE_RAVI)
#ifdef HAVE_MENU
#include <formats/rpdf.h>

static void gfx_thumbnail_pdf_pixels(struct texture_image *image)
{
   unsigned i;
   for (i = 0; i < image->width * image->height; i++)
   {
      uint32_t rgb = image->pixels[i];
      image->pixels[i] = 0xff000000u | (image->supports_rgba ?
            ((rgb & 255) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 255) : rgb);
   }
}
#endif

/* Use the file-backed readers for formats without a still decoder. */
typedef struct
{
   gfx_poster_tag_t request;
   struct texture_image image;
   int64_t duration;
   uint64_t bytes;
   enum image_type_enum type;
} gfx_file_poster_t;

static void gfx_file_poster_load(retro_task_t *task)
{
   gfx_thumbnail_tag_t *tag = (gfx_thumbnail_tag_t*)task->user_data;
   gfx_file_poster_t *poster = (gfx_file_poster_t*)task->task_data;
   struct texture_image *image = &poster->image;
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      goto finished;
#ifdef HAVE_MENU
   if (poster->type == IMAGE_TYPE_PDF)
   {
      rpdf_t *pdf = rpdf_open(tag->path);
      if (pdf)
      {
         int w, h;
         if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         {
            rpdf_close(pdf);
            goto finished;
         }
         poster->bytes = rpdf_file_size(pdf);
         image->pixels = rpdf_render(pdf, 0, &w, &h);
         if (image->pixels)
         {
            image->width = w;
            image->height = h;
            gfx_thumbnail_pdf_pixels(image);
         }
         rpdf_close(pdf);
      }
   }
#endif
#ifdef HAVE_RAVI
   if (poster->type == IMAGE_TYPE_AVI)
   {
      gfx_anim_preview_t *session = gfx_anim_preview_open(tag->path, 1);
      if (session)
      {
         unsigned w = VIDEO_SCALE_W(session->dims);
         unsigned h = VIDEO_SCALE_H(session->dims);
         const uint32_t *pixels;
         if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         {
            gfx_anim_preview_close(session);
            goto finished;
         }
         image_transfer_anim_stream_set_argb(session->stream, session->type,
               !image->supports_rgba);
         pixels = image_transfer_anim_stream_next(session->stream, session->type, NULL);
         if (pixels)
         {
            size_t bytes = (size_t)w * h * sizeof(*pixels);
            image->pixels = (uint32_t*)malloc(bytes);
            if (image->pixels)
            {
               memcpy(image->pixels, pixels, bytes);
               image->width = w;
               image->height = h;
            }
         }
         poster->duration = image_transfer_anim_stream_duration_ns(
               session->stream, session->type) / 1000;
         gfx_anim_preview_close(session);
      }
   }
#endif
   if (poster->request.bytes && !poster->bytes)
   {
      int64_t size = path_get_size(tag->path);
      poster->bytes = size > 0 ? (uint64_t)size : 0;
   }
   if (image->pixels)
      image_texture_scale(image, 0, 192);
finished:
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void gfx_file_poster_done(retro_task_t *task,
      void *data, void *userdata, const char *err)
{
   gfx_thumbnail_tag_t *tag = (gfx_thumbnail_tag_t*)userdata;
   gfx_file_poster_t *poster = (gfx_file_poster_t*)data;
   if (tag->list_id != gfx_thumb_st.list_id ||
       !gfx_thumbnail_has_file(tag->thumbnail, tag->path))
      tag->thumbnail = NULL;
   else if (poster && !err)
   {
      if (poster->request.bytes) *poster->request.bytes = poster->bytes;
      if (poster->request.duration) *poster->request.duration = poster->duration;
   }
   tag->path = NULL;
   gfx_thumbnail_still_landed(NULL, poster ? &poster->image : NULL, tag, -1,
         GFX_STILL_BORROW_TAG);
   if (poster)
      image_texture_free(&poster->image);
}

static bool gfx_file_poster_push(const char *path, size_t len,
      enum image_type_enum type, gfx_thumbnail_t *thumbnail,
      int64_t *duration, uint64_t *bytes)
{
   retro_task_t *task;
   gfx_thumbnail_tag_t *tag;
   gfx_file_poster_t *poster;
   if (len > (size_t)-1 - sizeof(*poster) - 1
         || !(task = task_init_with_state(sizeof(*poster) + len + 1)))
      return false;

   /* The queue owns the request, descriptor and path through completion. */
   poster = (gfx_file_poster_t*)task->state;
   memset(poster, 0, sizeof(*poster));
   tag = &poster->request.tag;
   memcpy(poster + 1, path, len + 1);
   tag->path = (const char*)(poster + 1);
   tag->thumbnail = thumbnail;
   tag->list_id = thumbnail->list_id;
   poster->request.duration = duration;
   poster->request.bytes = bytes;
   poster->type = type;
   poster->image.supports_rgba = gfx_thumbnail_use_rgba();
   task->task_data = poster;
   task->handler = gfx_file_poster_load;
   task->callback = gfx_file_poster_done;
   task->user_data = tag;
   if (task_queue_push(task))
      return true;
   free(task);
   return false;
}
#endif

/* A scan appends the child in place. The slot still identifies the
 * original folder by the hash computed before the worker started. */
static bool gfx_poster_current(const gfx_poster_tag_t *request)
{
   const gfx_thumbnail_tag_t *tag = &request->tag;
   gfx_thumbnail_t *thumb = tag->thumbnail;
   return tag->list_id == gfx_thumb_st.list_id && thumb
      && thumb->list_id == tag->list_id && request->file_hash
      && thumb->file_hash == request->file_hash
      && GFX_THUMB_STATUS_LOAD(&thumb->status) == GFX_THUMBNAIL_STATUS_PENDING;
}

static void gfx_thumbnail_poster_done(retro_task_t *task,
      void *data, void *userdata, const char *err)
{
   gfx_poster_tag_t *request = (gfx_poster_tag_t*)userdata;
   gfx_thumbnail_tag_t *tag = &request->tag;
   if (!gfx_poster_current(request))
      tag->thumbnail = NULL;
   else
   {
      void *stream, *buffer;
      size_t length;
      enum image_type_enum type;
      struct data_transfer *transfer;
      if (request->bytes)
         *request->bytes = task_image_source_size(task);
#if defined(HAVE_MENU) && !defined(GFX_MEDIA_ONLY) && (defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_MATERIALUI) || defined(HAVE_PIX16))
      if (tag->path && data && !err)
         menu_tiles_media_icon(tag->path, (struct texture_image*)data);
#endif
      if (task_image_detach_video_stream(task, &stream, &type,
               &transfer, &buffer, &length))
      {
         if (request->duration)
            *request->duration = image_transfer_anim_stream_duration_ns(stream, type) / 1000;
         image_transfer_anim_stream_free(stream, type);
         data_transfer_free(transfer);
      }
   }
   tag->path = NULL; /* Do not reopen an animation for a grid still. */
   gfx_thumbnail_still_landed(task, (struct texture_image*)data, tag, -1,
         GFX_STILL_TAKE_TAG);
}

/* Keep the folder as the slot identity. Resolve a child on the worker
 * without building a directory list or descending into subdirectories. */
static void gfx_thumbnail_folder_scan(retro_task_t *task)
{
   gfx_thumbnail_tag_t *tag = (gfx_thumbnail_tag_t*)task->user_data;
   struct RDIR *dir = NULL;
   unsigned remaining = 32, best = 0;
   char *child = (char*)task->state;
   size_t folder_len;
   size_t prefix = 0;
   if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      dir = retro_opendir(tag->path);
   folder_len = dir ? strlen(child) : 0;
   while (dir && remaining-- && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         && retro_readdir(dir))
   {
      const char *name = retro_dirent_get_name(dir);
      enum image_type_enum type;
      unsigned rank;
      size_t len;
      if (!name || !*name || *name == '.')
         continue;
      type = image_texture_get_type(name);
      if (type == IMAGE_TYPE_NONE)
         continue;
      rank = (image_type_is_movie(type)) ? 1 : 2;
      if (rank == 2 && (string_is_equal_noncase(name,"cover.jpg")
            || string_is_equal_noncase(name,"cover.png")
            || string_is_equal_noncase(name,"folder.jpg")
            || string_is_equal_noncase(name,"folder.png")))
         rank = 3;
      if (rank <= best || retro_dirent_is_dir(dir, NULL))
         continue;
      len = strlen(name);
      if (folder_len > PATH_MAX_LENGTH - 2 || len > PATH_MAX_LENGTH - 2 - folder_len)
         continue;
      /* Keep the prefix across candidates. A long path spills once,
       * even if a better cover appears later in the scan. */
      if (child == task->state && len >= NAME_MAX_LENGTH)
      {
         char *large = (char*)malloc(PATH_MAX_LENGTH);
         if (!large)
            break;
         memcpy(large, child, prefix ? prefix : folder_len + 1);
         child = large;
      }
      if (!prefix)
         prefix = fill_pathname_slash(child, folder_len + 2);
      memcpy(child + prefix, name, len + 1);
      best = rank;
      if (best == 3)
         break;
   }
   if (dir)
      retro_closedir(dir);
   task->task_data = best ? child : NULL;
   task_set_flags(task,RETRO_TASK_FLG_FINISHED,true);
}

static void gfx_thumbnail_folder_done(retro_task_t *task,
      void *data, void *userdata, const char *err)
{
   gfx_thumbnail_tag_t *tag = (gfx_thumbnail_tag_t*)userdata;
   bool borrowed = data == task->state;
   bool queued = false;
   if (gfx_poster_current((gfx_poster_tag_t*)userdata))
   {
      unsigned flags = GFX_THUMBNAIL_LOAD_FLAGS | TASK_IMAGE_LOAD_BORROW_IMAGES;
      /* Keep the inline child for tile artwork. Oversized names are
       * copied by the image task and their scan buffer is freed below. */
      tag->path = borrowed ? (const char*)data : NULL;
      if (borrowed)
         flags |= TASK_IMAGE_LOAD_BORROW_PATHS;
      queued = data && !err && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
            && task_push_image_load_ex((const char*)data, flags, 0, 192,
                  gfx_thumbnail_poster_done, tag);
      if (!queued)
         gfx_thumbnail_set_missing(tag->thumbnail);
   }
   if (!borrowed)
      free(data);
   if (!queued)
      free(tag);
}

/* Move an active poster on the menu thread. The decoder worker keeps
 * its player and session. Redirect presentation and pending releases
 * before the grid recycles the source slot. */
bool gfx_thumbnail_take_preview(gfx_thumbnail_t *dest, gfx_thumbnail_t *source,
      const char *path)
{
   gfx_surface_player_t *player;
   if (!dest || !source || dest == source
         || GFX_THUMB_STATUS_LOAD(&source->status) != GFX_THUMBNAIL_STATUS_AVAILABLE
         || !(source->flags & GFX_THUMB_FLAG_ANIM_ACTIVE)
         || (source->flags & GFX_THUMB_FLAG_MEDIA_ENDED)
         || !source->anim_player || !gfx_thumbnail_has_file(source, path))
      return false;

   gfx_thumbnail_reset(dest);
   if (source->flags & GFX_THUMB_FLAG_FADE_ACTIVE)
   {
      uintptr_t tag = (uintptr_t)&source->alpha;
      gfx_animation_kill_by_tag(&tag);
   }
   dest->texture = source->texture;
   dest->dims = source->dims;
   dest->alpha = 1.0f;
   dest->flags = source->flags & ~GFX_THUMB_FLAG_FADE_ACTIVE;
   dest->file_hash = source->file_hash;
   dest->anim = source->anim;
   dest->anim_type = source->anim_type;
   dest->anim_sess = source->anim_sess;
   dest->anim_buf = source->anim_buf;
   dest->anim_buf_len = source->anim_buf_len;
   dest->anim_dt = source->anim_dt;
   dest->anim_read_pending = source->anim_read_pending;
   dest->anim_windowed = source->anim_windowed;
   dest->anim_lifetime = source->anim_lifetime;
   dest->anim_player = source->anim_player;
   dest->anim_surface = source->anim_surface;
   retro_atomic_store_release_int(&dest->display_aspect,
         retro_atomic_load_acquire_int(&source->display_aspect));

   player = (gfx_surface_player_t*)dest->anim_player;
   player->surface = &dest->anim_surface;
   player->cb.user = dest;
   if (dest->anim_surface)
      ((gfx_surface_t*)dest->anim_surface)->user = dest;
   if (dest->anim_sess)
      ((gfx_anim_preview_t*)dest->anim_sess)->silent = false;
   gfx_surface_player_set_cap(player, gfx_thumbnail_downscale_cap());
   gfx_thumbnail_init_blank(source);
   GFX_THUMB_STATUS_STORE(&dest->status, GFX_THUMBNAIL_STATUS_AVAILABLE);
   return true;
}

void gfx_thumbnail_play_poster(gfx_thumbnail_t *thumbnail, const char *path,
      bool silent)
{
   enum image_type_enum type = image_texture_get_type(path);
   if ((!image_type_is_movie(type) && type != IMAGE_TYPE_GIF
            && type != IMAGE_TYPE_WEBP && type != IMAGE_TYPE_PNG)
         || GFX_THUMB_STATUS_LOAD(&thumbnail->status) != GFX_THUMBNAIL_STATUS_AVAILABLE
         || !gfx_thumbnail_has_file(thumbnail, path) || thumbnail->anim)
      return;
   gfx_thumbnail_anim_open(thumbnail, path);
   /* Only the focused preview needs its poster back. Leave silent
    * autoplay tiles on the normal first-frame release path. */
   if (!silent && thumbnail->anim_lifetime && thumbnail->anim_surface)
   {
      gfx_surface_t *still = (gfx_surface_t*)thumbnail->anim_surface;
      gfx_thumbnail_anim_lifetime_t *life =
         (gfx_thumbnail_anim_lifetime_t*)thumbnail->anim_lifetime;
      if (!still->num_slots && !still->imported && !still->inflight
            && still->handle && still->handle == thumbnail->texture)
      {
         life->poster = still;
         life->poster_dims = thumbnail->dims;
         life->poster_turns = thumbnail->flags & GFX_THUMB_FLAG_TURNS;
         thumbnail->anim_surface = NULL;
      }
   }
   if (thumbnail->anim_sess)
      ((gfx_anim_preview_t*)thumbnail->anim_sess)->silent = silent;
   if (thumbnail->anim_player)
      gfx_surface_player_set_cap((gfx_surface_player_t*)thumbnail->anim_player, 192);
}

bool gfx_thumbnail_stop_poster(gfx_thumbnail_t *thumbnail)
{
   gfx_thumbnail_anim_lifetime_t *life =
      (gfx_thumbnail_anim_lifetime_t*)thumbnail->anim_lifetime;
   if (!life || !life->poster_dims)
      return false;
   gfx_thumbnail_anim_close(thumbnail);
   return true;
}

void gfx_thumbnail_request_poster(const char *path, gfx_thumbnail_t *thumbnail,
      unsigned image_cap, int64_t *duration_us, uint64_t *bytes)
{
   gfx_thumbnail_tag_t *tag;
   gfx_poster_tag_t *request;
   size_t len;
   gfx_thumbnail_reset(thumbnail);
   thumbnail->file_hash = gfx_thumbnail_file_hash(path, &len);
   if (duration_us)
      *duration_us = 0;
#if defined(HAVE_MENU) || defined(HAVE_RAVI)
   if (duration_us || bytes)
   {
      enum image_type_enum type = image_texture_get_type_len(path, len);
      if (type == IMAGE_TYPE_PDF || type == IMAGE_TYPE_AVI)
      {
         thumbnail->list_id = gfx_thumb_st.list_id;
         GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
         if (!gfx_file_poster_push(path, len, type, thumbnail, duration_us, bytes))
            gfx_thumbnail_set_missing(thumbnail);
         return;
      }
   }
#endif
   /* Leave room to append the selected child directly to the folder. */
   if (!(tag = gfx_thumbnail_new_tag(path, len, sizeof(*request),
            !duration_us && !bytes ? NAME_MAX_LENGTH : 0)))
      return;
   request = (gfx_poster_tag_t*)tag;
   request->file_hash = thumbnail->file_hash;
   request->duration = duration_us;
   request->bytes = bytes;
   tag->thumbnail = thumbnail;
   tag->list_id = thumbnail->list_id = gfx_thumb_st.list_id;
   tag->upscale_threshold = 0;
   tag->park = false;
   tag->still_webp = false;
   tag->parked = NULL;
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
   if (!duration_us && !bytes)
   {
      retro_task_t *scan = task_queue_is_threaded() ? task_init() : NULL;
      if (scan)
      {
         scan->state = request + 1;
         scan->handler = gfx_thumbnail_folder_scan;
         scan->callback = gfx_thumbnail_folder_done;
         scan->user_data = tag;
         if (task_queue_push(scan))
            return;
         free(scan);
      }
      free(tag);
      gfx_thumbnail_set_missing(thumbnail);
   }
   else if (!task_push_image_load_ex(tag->path,
            GFX_THUMBNAIL_LOAD_FLAGS | TASK_IMAGE_LOAD_BORROW_PATHS
               | TASK_IMAGE_LOAD_BORROW_IMAGES,
            0, image_cap, gfx_thumbnail_poster_done, tag))
   {
      free(tag);
      gfx_thumbnail_set_missing(thumbnail);
   }
}

#ifdef HAVE_MENU
#include "../verbosity.h"
#include <array/array_storage.h>
#include <lists/dir_list.h>
#include <streams/image_texture_file.h>

/* Capture frontend state before dispatching any file I/O. */
struct gfx_spread_load
{
   unsigned cap;
   bool hidden;
   retro_atomic_int_t cancelled;
};

static void gfx_spread_load_init(struct gfx_spread_load *load)
{
   load->cap = gfx_thumbnail_downscale_cap();
   if (!load->cap) load->cap = 4096;
   load->hidden = config_get_ptr()->bools.show_hidden_files;
   retro_atomic_int_init(&load->cancelled, 0);
}

static bool gfx_spread_cancelled(void *data)
{
   struct gfx_spread_load *load = (struct gfx_spread_load*)data;
   return retro_atomic_load_acquire_int(&load->cancelled) != 0;
}

static bool gfx_thumbnail_read_page(struct texture_image *image,struct rpdf *pdf,
      unsigned page,const char *path,struct gfx_spread_load *load)
{
   if (pdf)
   {
      int w,h;
      image->pixels=rpdf_render_view(pdf,page,0,&w,&h);
      if (!image->pixels) return false;
      image->width=w;
      image->height=h;
      gfx_thumbnail_pdf_pixels(image);
      return true;
   }
   if (path)
   {
      image_texture_request_t request={0};
      /* Stream oversized stills into a bounded buffer before pairing
       * pages or returning to single-page view. */
      unsigned cap = load->cap;
      request.rgba=image->supports_rgba;
      if (!image_texture_load_request_sink_ex(image,path,&request,
               gfx_spread_cancelled,load,cap,
               &image_texture_downscale_sink) || !image->pixels)
         return false;
      image_texture_scale(image,0,cap);
      return true;
   }
   return false;
}

static uint32_t gfx_spread_pixel(uint32_t color,bool swap_rb)
{
   if (!swap_rb) return color;
   return (color&0xff00ff00u)|((color>>16)&255)|((color&255)<<16);
}

static bool gfx_spread_read_image(struct texture_image *image,struct rpdf *pdf,
      unsigned page,const char *path,gfx_anim_preview_t **animation,
      struct gfx_spread_load *load, const uint32_t **frame_out, bool *swap)
{
   if (gfx_spread_cancelled(load)) return false;
   if (animation && path && gfx_anim_preview_probe(path)==1)
   {
      gfx_anim_preview_t *session=gfx_anim_preview_open(path,1);
      bool argb=false;
      int delay;
      const uint32_t *frame=gfx_anim_preview_next(session,&delay,&argb);
      if (frame)
      {
         image->width = VIDEO_SCALE_W(session->dims);
         image->height = VIDEO_SCALE_H(session->dims);
         *frame_out = frame;
         *swap = argb == image->supports_rgba;
         *animation = session;
         return true;
      }
      gfx_anim_preview_close(session);
   }
   return gfx_thumbnail_read_page(image,pdf,page,path,load);
}

/* Round the 32.32 step up to preserve exact pixel boundaries.
 * For scaled widths up to 4092, accumulated error is less than
 * width / 2^32 < 1 / width, the smallest nonzero fractional gap. */
static uint64_t gfx_spread_step(unsigned source, unsigned width)
{
   return (((uint64_t)source << 32) + width - 1) / width;
}

/* Keep one copy of each loop under Clang. Otherwise it duplicates
 * the scaler in both callers and the blit in animation updates. */
#if defined(__clang__)
__attribute__((noinline))
#endif
static void gfx_spread_scale_line(uint32_t *dst, const uint32_t *src,
      unsigned width, uint64_t step, bool swap)
{
   uint64_t pos = 0;
   unsigned x;
   if (swap)
      for (x = 0; x < width; x++, pos += step)
         dst[x] = gfx_spread_pixel(src[pos >> 32], true);
   else
      for (x = 0; x < width; x++, pos += step)
         dst[x] = src[pos >> 32];
}

/* Write directly into the spread while the decoder still lends its frame. */
#if defined(__clang__)
__attribute__((noinline))
#endif
static void gfx_spread_blit(uint32_t *pixels, unsigned pitch, unsigned width,
      unsigned height, const uint32_t *frame, unsigned w, unsigned h, bool swap)
{
   uint64_t step = width && width != w ? gfx_spread_step(w, width) : 0;
   unsigned x, y;
   for (y = 0; y < height; y++)
   {
      const uint32_t *src = frame + (size_t)((uint64_t)y * h / height) * w;
      uint32_t *dst = pixels + (size_t)y * pitch;
      if (width == w)
      {
         if (!swap)
            memcpy(dst, src, width * sizeof(*dst));
         else
            for (x = 0; x < width; x++)
               dst[x] = gfx_spread_pixel(src[x], true);
      }
      else
         gfx_spread_scale_line(dst, src, width, step, swap);
   }
}

/* Take the outgoing row only after decoding succeeds. Match dimensions
 * exactly so a smaller page never pins a larger allocation. */
static uint32_t *gfx_spread_pixels(struct texture_image *slot,
      unsigned width, unsigned height)
{
   size_t count = (size_t)width * height;
   if (slot && slot->pixels && !slot->compressed
         && slot->width == width && slot->height == height)
   {
      uint32_t *pixels = slot->pixels;
      slot->pixels = NULL;
      return pixels;
   }
   if (!height || count / height != width || count > SIZE_MAX / sizeof(uint32_t))
      return NULL;
   return (uint32_t*)malloc(count * sizeof(uint32_t));
}

static bool gfx_thumbnail_compose_view(struct texture_image *image,struct rpdf *pdf,
      unsigned page,const char *path,const char *next_path,bool spread,unsigned *split,gfx_anim_preview_t **animations,
      struct gfx_spread_load *load, struct texture_image *slot)
{
   struct texture_image other={0};
   const uint32_t *first = NULL, *second = NULL;
   bool swap_first = false, swap_second = false;
   uint32_t *pixels;
   unsigned y, left, right, w, h;
   double scale;
   if (split) *split = 0;
   other.supports_rgba = image->supports_rgba;
   if (!gfx_spread_read_image(image, pdf, page, path, animations, load,
            &first, &swap_first))
      return false;
   if (!spread || (pdf && page + 1 >= rpdf_pages(pdf)) || (!pdf && !next_path)
         || !gfx_spread_read_image(&other, pdf, page + 1, next_path,
            animations ? animations + 1 : NULL, load, &second, &swap_second))
      goto single;
   /* Fit both pages at equal height, bounded by the upload texture size. */
   h=MAX(image->height,other.height);
   scale=(double)image->width/image->height+(double)other.width/other.height;
   if (h>4096) h=4096;
   if (h*scale>4092) h=MAX(1u,(unsigned)(4092/scale));
   left=MAX(1u,(unsigned)((double)image->width*h/image->height));
   right=MAX(1u,(unsigned)((double)other.width*h/other.height));
   if (left > 4092 || right > 4092)
      goto single;
   w = left + 4 + right;
   if (!(pixels = gfx_spread_pixels(slot, w, h)))
      goto single;
   gfx_spread_blit(pixels, w, left, h, first ? first : image->pixels,
         image->width, image->height, swap_first);
   for (y = 0; y < h; y++)
      memset(pixels + y * w + left, 0, 4 * sizeof(*pixels));
   gfx_spread_blit(pixels + left + 4, w, right, h, second ? second : other.pixels,
         other.width, other.height, swap_second);
   if (split) *split = left;
   image_texture_free(image);
   image->pixels = pixels;
   image->width = w;
   image->height = h;
   image->supports_rgba = other.supports_rgba;
   if (second)
      gfx_anim_preview_rewind(animations[1]);
   goto done;

single:
   if (second)
   {
      gfx_anim_preview_close(animations[1]);
      animations[1] = NULL;
   }
   /* A lone page must outlive the decoder's next frame. */
   if (first)
   {
      if (!(image->pixels = gfx_spread_pixels(slot, image->width, image->height)))
      {
         image_texture_free(&other);
         gfx_anim_preview_close(animations[0]);
         animations[0] = NULL;
         return gfx_thumbnail_read_page(image, pdf, page, path, load);
      }
      gfx_spread_blit(image->pixels, image->width, image->width, image->height,
            first, image->width, image->height, swap_first);
   }
done:
   if (first)
      gfx_anim_preview_rewind(animations[0]);
   image_texture_free(&other);
   return true;
}

bool gfx_thumbnail_read_view(struct texture_image *image,struct rpdf *pdf,
      unsigned page,const char *path,const char *next_path,bool spread)
{
   struct gfx_spread_load load;
   gfx_spread_load_init(&load);
   return gfx_thumbnail_compose_view(image,pdf,page,path,next_path,spread,NULL,NULL,&load,NULL);
}

struct gfx_spread_animation
{
   gfx_anim_preview_t *session;
   int64_t due;
   unsigned x, width;
};

struct gfx_spread_reader
{
   struct rpdf *pdf;
   char *file_paths;
   char **files;
   unsigned count,start,width,height,first[2];
   unsigned path_prefix, path_stride;
   double position;
   bool rgba;
   bool dirty[2]; /* Cached rows changed since the last successful draw. */
   uint8_t borrowed_slot; /* One-based, zero for the composed viewport. */
   struct gfx_spread_load *load;
   struct gfx_spread_animation animations[2][2];
   struct texture_image rows[2];
   struct texture_image view;
};

static void gfx_spread_clear_animations(struct gfx_spread_reader *r,unsigned slot)
{
   unsigned i;
   for (i=0;i<2;i++)
      gfx_anim_preview_close(r->animations[slot][i].session);
   memset(r->animations[slot],0,sizeof(r->animations[slot]));
}

/* An unscaled row always hides these lines, even during fractional
 * scrolling. Its cache key fixes the row number across Home changes. */
static void gfx_spread_separator(struct texture_image *image)
{
   memset(image->pixels, 0, (size_t)MIN(image->height, 3u)
         * image->width * sizeof(*image->pixels));
}

bool gfx_spread_animate(struct gfx_spread_reader *r,int64_t now)
{
   unsigned row,side;
   bool changed=false;
   if (!r || !r->files) return false;
   for (row=(unsigned)r->position;row<(unsigned)r->position+1u+(r->position>(unsigned)r->position);row++)
   {
      unsigned slot=row%2;
      struct texture_image *image=&r->rows[slot];
      for (side=0;side<2;side++)
      {
         struct gfx_spread_animation *a=&r->animations[slot][side];
         gfx_anim_preview_t *session=a->session;
         const uint32_t *frame=NULL;
         bool argb=false;
         int duration;
         unsigned w,h;
         if (!session || now<a->due) continue;
         if (gfx_anim_preview_feed(session))
         {
            frame=gfx_anim_preview_next(session,&duration,&argb);
            if (!frame)
            {
               gfx_anim_preview_rewind(session);
               frame=gfx_anim_preview_next(session,&duration,&argb);
            }
         }
         if (!frame)
         {
            gfx_anim_preview_close(session);
            a->session=NULL;
            continue;
         }
         w=VIDEO_SCALE_W(session->dims);
         h=VIDEO_SCALE_H(session->dims);
         gfx_spread_blit(image->pixels + a->x, image->width, a->width,
               image->height, frame, w, h, argb == r->rgba);
         r->dirty[slot] = true;
         a->due=now+(int64_t)duration*1000;
         changed=true;
      }
      if (changed && row && r->borrowed_slot == slot + 1)
         gfx_spread_separator(image);
   }
   return changed;
}

void gfx_spread_close(struct gfx_spread_reader *r)
{
   if (!r) return;
   gfx_spread_clear_animations(r,0);
   gfx_spread_clear_animations(r,1);
   free(r->file_paths);
   image_texture_free(&r->rows[0]);
   image_texture_free(&r->rows[1]);
   image_texture_free(&r->view);
   free(r);
}

static bool gfx_spread_scan_active(void *data)
{
   return !gfx_spread_cancelled(data);
}

struct gfx_spread_scan
{
   struct gfx_spread_reader *reader;
   struct retro_array_size storage;
   size_t prefix, longest;
};

static bool gfx_spread_add_file(void *ctx, const char *name, int type)
{
   struct gfx_spread_scan *scan = (struct gfx_spread_scan*)ctx;
   struct gfx_spread_reader *r = scan->reader;
   size_t start = scan->storage.count;
   size_t bytes = strlen(name) + 1;
   (void)type;
   if (scan->prefix >= PATH_MAX_LENGTH || bytes > PATH_MAX_LENGTH - scan->prefix)
      return true;
   if (r->count == UINT_MAX || bytes > SIZE_MAX - start)
      return false;
   if (!RETRO_ARRAY_RESERVE(char, r->file_paths, scan->storage, start + bytes))
      return false;
   memcpy(r->file_paths + start, name, bytes);
   scan->storage.count += bytes;
   scan->longest = MAX(scan->longest, bytes);
   r->count++;
   return true;
}

static int gfx_spread_compare_files(const void *a, const void *b)
{
   return dir_list_compare_paths(*(char *const*)a, *(char *const*)b, false);
}

static bool gfx_spread_list(struct gfx_spread_reader *r, const char *selected,
      unsigned *page, bool hidden, struct gfx_spread_load *load)
{
   char *dir;
   const char *name = path_basename(selected);
   struct gfx_spread_scan scan = {0};
   dir_list_iter_t *iter;
   int result;
   unsigned i;
   size_t offset, padding, total;
   char *path;
   if (load && gfx_spread_cancelled(load))
      return false;
   scan.reader = r;
   /* Open the directory from the first path slot. The iterator keeps
    * its own directory handle, so the slot can grow during the walk. */
   total = strlen(selected);
   total = total < PATH_MAX_LENGTH ? total + 1 : PATH_MAX_LENGTH;
   if (!RETRO_ARRAY_RESERVE(char, r->file_paths, scan.storage,
            total <= 128 ? MAX(total * 4, 16) : total))
      return false;
   dir = r->file_paths;
   scan.prefix = fill_pathname_basedir(dir, selected, total);
   iter = dir_list_iter_new_sink(dir, "png|jpg|jpeg|bmp|tga|webp|dds|gif",
         false, hidden, false, gfx_spread_add_file, &scan);
   if (!iter)
      return false;
   if (scan.prefix && scan.prefix < PATH_MAX_LENGTH - 1
         && dir[scan.prefix - 1] != '/' && dir[scan.prefix - 1] != '\\')
   {
      dir[scan.prefix++] = '/';
      dir[scan.prefix] = '\0';
   }
   scan.storage.count = scan.prefix;
   result = dir_list_iter_step(iter, load ? gfx_spread_scan_active : NULL, load);
   dir_list_iter_free(iter);
   if (result <= 0 || !r->count || (load && gfx_spread_cancelled(load)))
      return false;

   /* Place the aligned index in the path buffer's spare capacity.
    * Grow exactly once if needed, before taking any pointers into it. */
   offset = scan.storage.count;
   /* One page already has its full path. A pair needs only one extra
    * prefix. Larger directories share two reusable decode paths. */
   if (r->count == 2)
      offset += scan.prefix;
   else if (r->count > 2 && scan.prefix)
   {
      r->path_prefix = (unsigned)scan.prefix;
      r->path_stride = (unsigned)(scan.prefix + scan.longest);
      if (offset > SIZE_MAX - 2 * r->path_stride)
         return false;
      offset += 2 * r->path_stride;
   }
   padding = (sizeof(char*) - offset % sizeof(char*)) % sizeof(char*);
   if (padding > SIZE_MAX - offset)
      return false;
   offset += padding;
   if (r->count > (SIZE_MAX - offset) / sizeof(*r->files))
      return false;
   total = offset + r->count * sizeof(*r->files);
   if (total > scan.storage.capacity)
   {
      path = (char*)realloc(r->file_paths, total);
      if (!path)
         return false;
      r->file_paths = path;
   }
   r->files = (char**)(r->file_paths + offset);
   path = r->file_paths + scan.prefix;
   for (i = 0; i < r->count; i++)
   {
      r->files[i] = path;
      path += strlen(path) + 1;
   }
   if (r->count == 2 && scan.prefix)
   {
      char *second = r->files[1];
      memmove(second + scan.prefix, second, path - second);
      memcpy(second, r->file_paths, scan.prefix);
      r->files[1] += scan.prefix;
   }
   else if (r->path_stride)
   {
      path = (char*)r->files - 2 * r->path_stride;
      memcpy(path, r->file_paths, scan.prefix);
      memcpy(path + r->path_stride, r->file_paths, scan.prefix);
   }
   qsort(r->files, r->count, sizeof(*r->files), gfx_spread_compare_files);
   *page = r->count;
   for (i = 0; i < r->count; i++)
   {
      if (*page == r->count && string_is_equal(name, path_basename(r->files[i])))
         *page = i;
      if (r->count <= 2)
         r->files[i] -= scan.prefix;
   }
   return true;
}

static struct gfx_spread_reader *gfx_spread_open_internal(struct rpdf *pdf,
      unsigned page,const char *path,bool rgba,bool hidden,struct gfx_spread_load *load)
{
   struct gfx_spread_reader *r=(struct gfx_spread_reader*)calloc(1,sizeof(*r));
   if (!r) return NULL;
   r->first[0]=r->first[1]=~0u;
   r->pdf=pdf; r->rgba=rgba;
   if (pdf) r->count=rpdf_pages(pdf);
   else if (path)
   {
      if (!gfx_spread_list(r, path, &page, hidden, load))
      {
         gfx_spread_close(r);
         return NULL;
      }
   }
   if (page>=r->count) { gfx_spread_close(r); return NULL; }
   r->start=page%2;
   r->position=(page-r->start)/2;
   return r;
}

struct gfx_spread_reader *gfx_spread_open(struct rpdf *pdf,unsigned page,const char *path,bool rgba)
{
   return gfx_spread_open_internal(pdf,page,path,rgba,config_get_ptr()->bools.show_hidden_files,NULL);
}

/* Both paths remain valid through composition, including fallback
 * decoding of the first page. Open decoders own their file handles. */
static const char *gfx_spread_path(struct gfx_spread_reader *r,
      unsigned page, unsigned side)
{
   char *path;
   if (!r->files || page >= r->count)
      return NULL;
   if (!r->path_stride)
      return r->files[page];
   path = (char*)r->files - (2 - side) * r->path_stride;
   memcpy(path + r->path_prefix, r->files[page], strlen(r->files[page]) + 1);
   return path;
}

static struct texture_image *gfx_spread_row(struct gfx_spread_reader *r,unsigned row)
{
   gfx_anim_preview_t *sessions[2]={NULL,NULL};
   unsigned first=r->start+row*2,slot=row%2,split,side;
   bool preserve = r->borrowed_slot == slot + 1;
   struct texture_image image={0};
   struct gfx_spread_load local;
   image.supports_rgba=r->rgba;
   if (r->first[slot]==first) return &r->rows[slot];
   if (!r->load) gfx_spread_load_init(&local);
   if (!gfx_thumbnail_compose_view(&image, r->pdf, first,
         gfx_spread_path(r, first, 0), gfx_spread_path(r, first + 1, 1),
         true, &split, r->files ? sessions : NULL,
         r->load ? r->load : &local, preserve ? &r->view : &r->rows[slot]))
   { image_texture_free(&image); return NULL; }
   if (!split) gfx_anim_preview_close(sessions[1]);
   gfx_spread_clear_animations(r,slot);
   for (side=0;r->files && side<(split ? 2u : 1u);side++)
   {
      struct gfx_spread_animation *a=&r->animations[slot][side];
      a->session=sessions[side];
      a->x=side ? split+4 : 0;
      a->width=side ? image.width-a->x : (split ? split : image.width);
   }
   /* Keep the displayed row available if the next decode fails.
    * Its allocation becomes the viewport when the cache evicts it. */
   if (preserve)
   {
      image_texture_free(&r->view);
      r->view = r->rows[slot];
      r->borrowed_slot = 0;
   }
   else
      image_texture_free(&r->rows[slot]);
   r->dirty[slot] = true;
   r->rows[slot]=image; r->first[slot]=first;
   return &r->rows[slot];
}

/* Borrow a viewport assembled from the two rows intersecting the scroll position. */
const struct texture_image *gfx_spread_view(const struct gfx_spread_reader *reader)
{
   return reader->borrowed_slot
      ? &reader->rows[reader->borrowed_slot - 1] : &reader->view;
}

/* Draw the visible strip of one spread. The first three scanlines
 * separate successive rows. Only clear pixels the image won't cover. */
static void gfx_spread_draw_strip(const struct gfx_spread_reader *r,
      const struct texture_image *src, unsigned row, unsigned first,
      unsigned lines, uint32_t *dst)
{
   size_t pitch = r->width * sizeof(*dst);
   unsigned y;
   unsigned gap = row && first < 3 ? MIN(3 - first, lines) : 0;
   if (gap)
   {
      memset(dst, 0, gap * pitch);
      first += gap;
      lines -= gap;
      dst += (size_t)gap * r->width;
   }
   if (!lines)
      return;
   if (src->width == r->width && src->height == r->height)
   {
      memcpy(dst, src->pixels + (size_t)first * r->width, lines * pitch);
      return;
   }

   {
      double scale = MIN((double)r->width / src->width,
            (double)r->height / src->height);
      unsigned sw = MAX(1u, (unsigned)(src->width * scale));
      unsigned sh = MAX(1u, (unsigned)(src->height * scale));
      unsigned dx = (r->width - sw) / 2;
      unsigned dy = (r->height - sh) / 2;
      unsigned right = r->width - sw - dx;
      uint64_t step = sw != src->width ? gfx_spread_step(src->width, sw) : 0;
      for (y = first; y < first + lines; y++, dst += r->width)
      {
         const uint32_t *line;
         if (y < dy || y >= dy + sh)
         {
            memset(dst, 0, pitch);
            continue;
         }
         line = src->pixels + (size_t)((uint64_t)(y - dy) * src->height / sh) * src->width;
         if (dx)
            memset(dst, 0, dx * sizeof(*dst));
         if (sw == src->width)
            memcpy(dst + dx, line, sw * sizeof(*dst));
         else
            gfx_spread_scale_line(dst + dx, line, sw, step, false);
         if (right)
            memset(dst + dx + sw, 0, right * sizeof(*dst));
      }
   }
}

bool gfx_spread_move(struct gfx_spread_reader *r,float rows,struct texture_image *out,unsigned *page)
{
   unsigned row,offset;
   unsigned last;
   double position;
   struct texture_image *top,*bottom=NULL;
   if (!r) return false;
   /* Opening on an odd index anchors pairs there. Re-pair from file
    * zero on Home, restoring the old alignment if decoding fails. */
   if (rows == GFX_SPREAD_HOME && r->start)
   {
      r->start = 0;
      if (!gfx_spread_row(r, 0))
      {
         r->start = 1;
         return false;
      }
   }
   last=(r->count-1-r->start)/2;
   position=r->position+rows;
   if (position<0) position=0;
   if (position>last) position=last;
   row=(unsigned)position;
   if (!(top=gfx_spread_row(r,row))) return false;
   if (position>row && row<last && !(bottom=gfx_spread_row(r,row+1))) return false;
   if (!r->width)
   {
      r->width=MIN(top->width,2560u);
      r->height=MAX(1u,(unsigned)((uint64_t)top->height*r->width/top->width));
      if (r->height>4096) { r->width=MAX(1u,r->width*4096/r->height); r->height=4096; }
   }
   offset=(unsigned)((position-row)*r->height);
   if (!offset && top->width == r->width && top->height == r->height
         && !top->compressed)
   {
      unsigned slot = row % 2;
      if (row && r->borrowed_slot != slot + 1)
         gfx_spread_separator(top);
      r->borrowed_slot = slot + 1;
   }
   else
   {
      /* Animation refreshes keep the same crop. A move or a switch
       * from a borrowed row invalidates both visible strips. */
      bool redraw = position != r->position || r->borrowed_slot || !r->view.pixels;
      if (!r->view.pixels)
      {
         r->view.pixels = gfx_spread_pixels(NULL, r->width, r->height);
         if (!r->view.pixels)
            return false;
         r->view.width = r->width;
         r->view.height = r->height;
         r->view.supports_rgba = r->rgba;
      }
      r->borrowed_slot = 0;
      if (redraw || r->dirty[row % 2])
         gfx_spread_draw_strip(r, top, row, offset, r->height - offset, r->view.pixels);
      if (offset && (redraw || r->dirty[(row + 1) % 2]))
         gfx_spread_draw_strip(r, bottom, row + 1, 0, offset,
               r->view.pixels + (size_t)(r->height - offset) * r->width);
   }
   r->dirty[0] = r->dirty[1] = false;
   r->position=position;
   *page=r->start+2*row;
   *out = *gfx_spread_view(r);
   return true;
}

/* A file reader is exclusively owned by the worker until the main-thread
 * callback returns it. The displayed texture stays with the viewer. */
struct gfx_spread_job
{
   struct gfx_spread_load load;
   struct gfx_spread_job **slot;
   struct gfx_spread_reader **current;
   struct gfx_spread_reader *reader;
   gfx_spread_present_t present;
   void *owner;
   struct texture_image image;
   unsigned page;
   float rows;
   bool moving, spread, ready, pending_home;
   /* Only layout changes carry an owned path after the job. */
};

void gfx_spread_cancel(struct gfx_spread_job **slot)
{
   struct gfx_spread_job *job = *slot;
   if (!job) return;
   /* Only the main thread touches slot or dereferences owner. */
   *slot = NULL;
   job->slot = NULL;
   retro_atomic_store_release_int(&job->load.cancelled, 1);
}

void gfx_thumbnail_leave_spread(gfx_thumbnail_t *t)
{
   /* A scroll has borrowed the reader. Let it return the cache, but
    * discard the pending frame when the viewer is no longer visible. */
   if (t && t->spread_job)
      retro_atomic_store_release_int(&t->spread_job->load.cancelled, 1);
}

static void gfx_spread_load_task(retro_task_t *task)
{
   struct gfx_spread_job *job = (struct gfx_spread_job*)task->state;
   const char *path = job->moving ? NULL : (const char*)(job + 1);
   if (!gfx_spread_cancelled(&job->load) &&
         !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      if (!job->spread)
         job->ready = gfx_thumbnail_read_page(&job->image,NULL,0,path,&job->load);
      else
      {
         if (!job->moving)
            job->reader = gfx_spread_open_internal(NULL,0,path,
                  job->image.supports_rgba,job->load.hidden,&job->load);
         if (job->reader)
         {
            job->reader->load = &job->load;
            job->ready = gfx_spread_move(job->reader,job->rows,&job->image,&job->page);
            job->reader->load = NULL;
         }
      }
   }
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void gfx_spread_loaded(retro_task_t *task, void *data,
      void *userdata, const char *err)
{
   struct gfx_spread_job *job = (struct gfx_spread_job*)task->state;
   if (job->slot)
   {
      bool shown;
      *job->slot = NULL;
      shown = job->ready && !err && !gfx_spread_cancelled(&job->load)
         && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         && job->present(job->owner,&job->image,job->page,job->spread);
      /* A failed scroll still owns the previously displayed rows. */
      if (shown || job->moving)
      {
         gfx_spread_close(*job->current);
         *job->current = job->reader;
         job->reader = NULL;
         if (job->pending_home && shown)
            gfx_spread_request(job->slot, job->current, job->owner,
                  job->present, NULL, true, false, GFX_SPREAD_HOME);
      }
   }
   if (!job->spread) image_texture_free(&job->image);
   gfx_spread_close(job->reader);
}

/* A path toggles the layout. A scroll passes NULL and lends the current
 * reader to the task. Cached animation refreshes stay synchronous. */
bool gfx_spread_request(struct gfx_spread_job **slot,struct gfx_spread_reader **current,
      void *owner,gfx_spread_present_t present,const char *path,bool spread,
      bool rgba,float rows)
{
   struct gfx_spread_job *job;
   retro_task_t *task;
   size_t bytes = 0;
   if (*slot)
   {
      if (rows == GFX_SPREAD_HOME && (*slot)->moving)
         (*slot)->pending_home = true;
      if (path && !(*slot)->moving) gfx_spread_cancel(slot);
      return true;
   }
   if (!path)
   {
      struct gfx_spread_reader *r = *current;
      double pos;
      unsigned row, last;
      if (!r || !rows || !spread) return false;
      if (rows == GFX_SPREAD_HOME)
         goto queue_move;
      /* A cache hit needs no file I/O. Keep wheel repeats immediate. */
      last = (r->count - 1 - r->start) / 2;
      pos = r->position + rows;
      if (pos < 0) pos = 0;
      if (pos > last) pos = last;
      row = (unsigned)pos;
      if (r->first[row%2] == r->start + 2*row &&
            (pos == row || r->first[(row+1)%2] == r->start + 2*(row+1)))
         return false;
   }
queue_move:
   if (path)
   {
      bytes = strlen(path);
      if (bytes >= PATH_MAX_LENGTH)
         return false;
      bytes++;
   }
   if (!(task = task_init_with_state(sizeof(*job) + bytes)))
      return false;
   job = (struct gfx_spread_job*)task->state;
   memset(job, 0, sizeof(*job));
   if (path)
      memcpy(job + 1, path, bytes);
   gfx_spread_load_init(&job->load);
   job->slot = slot;
   job->current = current;
   job->owner = owner;
   job->present = present;
   job->image.supports_rgba = rgba;
   job->rows = rows;
   job->moving = !path;
   job->spread = spread;
   if (job->moving)
   {
      job->reader = *current;
      *current = NULL;
   }
   *slot = job;
   task->handler = gfx_spread_load_task;
   task->callback = gfx_spread_loaded;
   if (task_queue_push(task)) return true;
   *slot = NULL;
   if (job->moving) *current = job->reader;
   free(task);
   return false;
}

bool gfx_thumbnail_show_image(gfx_thumbnail_t *thumbnail, struct texture_image *image)
{
   gfx_surface_t *surface;
   if (!image || !image->pixels || !VIDEO_SCALE_FITS(image->width, image->height))
      return false;
   if (gfx_thumbnail_use_rgba())
   {
      size_t i;
      for (i = 0; i < (size_t)image->width * image->height; i++)
      {
         uint32_t pixel = image->pixels[i];
         image->pixels[i] = (pixel & 0xff00ff00u)
               | ((pixel & 0xffu) << 16) | ((pixel >> 16) & 0xffu);
      }
      image->supports_rgba = true;
   }
   gfx_thumbnail_reset(thumbnail);
   surface = gfx_thumbnail_anim_surface(thumbnail, 0, 0, 0);
   if (!gfx_surface_submit_image_now_borrowed(surface, image))
      return false;
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
   thumbnail->clipboard_image = true;
   gfx_thumbnail_surface_shown(thumbnail, surface, 0, false);
   return true;
}

static bool gfx_thumbnail_present_spread(void *user,struct texture_image *image,
      unsigned page,bool spread)
{
   gfx_thumbnail_t *t = (gfx_thumbnail_t*)user;
   gfx_surface_t *surface = gfx_thumbnail_anim_surface(t,0,0,0);
   if (!gfx_surface_submit_image_now_borrowed(surface,image)) return false;
   t->document_page = page;
   t->spread = spread;
   gfx_thumbnail_surface_shown(t,surface,0,false);
   return true;
}

bool gfx_thumbnail_scroll_spread(void *user,float rows)
{
   gfx_thumbnail_t *t=(gfx_thumbnail_t*)user;
   struct texture_image view={0};
   gfx_surface_t *surface;
   unsigned page;
   if (!t->document && rows && task_queue_is_threaded() &&
         gfx_spread_request(&t->spread_job,&t->reader,t,gfx_thumbnail_present_spread,
            NULL,true,false,rows))
      return true;
   if (!gfx_spread_move(t->reader,rows,&view,&page)) return false;
   surface=gfx_thumbnail_anim_surface(t,0,0,0);
   if (!gfx_surface_submit_image_now_borrowed(surface,&view)) return false;
   t->document_page=page;
   gfx_thumbnail_surface_shown(t,surface,0,false);
   return true;
}

static bool gfx_thumbnail_show_view(gfx_thumbnail_t *thumbnail,unsigned page,const char *path,bool spread)
{
   struct texture_image image = {0};
   gfx_surface_t *surface;
   bool shown;
   image.supports_rgba=gfx_thumbnail_use_rgba();
   if (spread)
   {
      struct gfx_spread_reader *old=thumbnail->reader;
      thumbnail->reader=gfx_spread_open(thumbnail->document,page,path,image.supports_rgba);
      if (!gfx_thumbnail_scroll_spread(thumbnail,0))
      { gfx_spread_close(thumbnail->reader); thumbnail->reader=old; return false; }
      gfx_spread_close(old);
      thumbnail->spread=true;
      return true;
   }
   if (!gfx_thumbnail_read_view(&image,thumbnail->document,page,path,NULL,false))
   { image_texture_free(&image); return false; }
   surface = gfx_thumbnail_anim_surface(thumbnail, 0, 0, 0);
   shown = gfx_surface_submit_image_now_borrowed(surface, &image);
   if (shown && thumbnail->document) RARCH_LOG("[PDF] Displaying page %u/%u (%dx%d).\n", page+1, rpdf_pages(thumbnail->document), image.width, image.height);
   image_texture_free(&image);
   if (!shown) return false;
   gfx_spread_close(thumbnail->reader); thumbnail->reader=NULL;
   thumbnail->spread=spread;
   thumbnail->document_page = page;
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
   gfx_thumbnail_surface_shown(thumbnail, surface, 0, false);
   return true;
}


static bool gfx_thumbnail_document_page(gfx_thumbnail_t *t,unsigned page)
{
   return gfx_thumbnail_show_view(t,page,NULL,t->spread);
}

bool gfx_thumbnail_toggle_spread(void *user,const char *path)
{
   gfx_thumbnail_t *t=(gfx_thumbnail_t*)user;
   if (!t->document && path && task_queue_is_threaded())
      return gfx_spread_request(&t->spread_job,&t->reader,t,gfx_thumbnail_present_spread,
            path,!t->spread,gfx_thumbnail_use_rgba(),0);
   return gfx_thumbnail_show_view(t,t->document_page,path,!t->spread);
}

bool gfx_thumbnail_document_chapter(void *user, bool next)
{
   gfx_thumbnail_t *t = (gfx_thumbnail_t*)user;
   unsigned page = rpdf_chapter_step(t->document, t->document_page, next);
   return page == t->document_page || gfx_thumbnail_document_page(t, page);
}

void gfx_thumbnail_document_boundary(void *user, bool last)
{
   gfx_thumbnail_t *t = (gfx_thumbnail_t*)user;
   unsigned count = t && t->document ? rpdf_pages(t->document) : 0;
   unsigned page = last && count ? count - 1 : 0;
   if (count && page != t->document_page)
      gfx_thumbnail_document_page(t, page);
}

bool gfx_thumbnail_document_step(void *user, bool next)
{
   gfx_thumbnail_t *thumbnail = (gfx_thumbnail_t*)user;
   unsigned page;
   if (!thumbnail || !thumbnail->document) return false;
   page = thumbnail->document_page;
   if (next && page+(thumbnail->spread ? 2u : 1u) < rpdf_pages(thumbnail->document))
      gfx_thumbnail_document_page(thumbnail, page+(thumbnail->spread ? 2 : 1));
   else if (!next && page)
      gfx_thumbnail_document_page(thumbnail, page-(thumbnail->spread && page>=2 ? 2 : 1));
   return true;
}
#endif

#ifdef HAVE_MENU
static void gfx_thumbnail_open_document(gfx_thumbnail_t *thumbnail,const char *path)
{
   thumbnail->document = rpdf_open(path);
   if (thumbnail->document && !gfx_thumbnail_document_page(thumbnail, 0))
   {
      rpdf_close(thumbnail->document);
      thumbnail->document = NULL;
   }
}
#endif

#ifdef HAVE_NETWORKING
bool gfx_thumbnail_request_http_movie(const char *url, gfx_thumbnail_t *thumbnail)
{
   /* Expanding a live browser preview must keep its decoder and clock. */
   if (thumbnail->http_movie && gfx_thumbnail_has_file(thumbnail, url))
      return true;
   gfx_thumbnail_reset(thumbnail);
   thumbnail->file_hash = gfx_thumbnail_file_hash(url, NULL);
#ifdef __EMSCRIPTEN__
   thumbnail->http_movie = gfx_web_movie_open(thumbnail, url);
#else
   thumbnail->http_movie = gfx_thumbnail_try_video_open(thumbnail, url,
         gfx_anim_preview_path_type(url), NULL, NULL);
#endif
   return thumbnail->http_movie;
}
#endif

void gfx_thumbnail_request_file(
      const char *file_path, gfx_thumbnail_t *thumbnail,
      unsigned gfx_thumbnail_upscale_threshold)
{
   gfx_thumbnail_request_file_ex(file_path, thumbnail,
         gfx_thumbnail_upscale_threshold, true);
}

void gfx_thumbnail_request_file_ex(
      const char *file_path, gfx_thumbnail_t *thumbnail,
      unsigned gfx_thumbnail_upscale_threshold, bool allow_music)
{
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;
   gfx_thumbnail_tag_t *thumbnail_tag = NULL;
   bool audio_only = false;
   bool still_webp = false;
   size_t path_len;
   enum image_type_enum type;

   if (!thumbnail)
      return;

   /* Reset thumbnail, then set 'missing' status by default
    * (saves a number of checks later) */
   gfx_thumbnail_reset(thumbnail);
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);

   /* Check if file path is valid */
   if (   (!file_path || !*file_path)
       || (!path_contains_compressed_file(file_path) && !path_is_valid(file_path)))
      return;

   thumbnail->file_hash = gfx_thumbnail_file_hash(file_path, &path_len);
   type = image_texture_get_type_len(file_path, path_len);

#ifdef HAVE_MENU
   if (type == IMAGE_TYPE_PDF)
   {
      gfx_thumbnail_open_document(thumbnail, file_path);
      return;
   }
#endif

   /* Video containers take the sliding window before the still task
    * is ever queued; see gfx_thumbnail_try_video_open. */
   if (gfx_thumbnail_try_video_open(thumbnail, file_path,
            type, allow_music ? &audio_only : NULL, &still_webp))
      return;
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (audio_only && gfx_thumbnail_request_music_file(file_path, thumbnail))
      return;
#endif

   /* Load thumbnail */
   if (gfx_thumbnail_unpark(thumbnail, file_path, gfx_thumbnail_upscale_threshold))
      return;
   if (!(thumbnail_tag = gfx_thumbnail_new_tag(file_path, path_len, sizeof(*thumbnail_tag), 0)))
      return;

   /* Configure user data.
    *
    * The path matters beyond identifying the load: it is what
    * gfx_thumbnail_handle_upload hands to gfx_thumbnail_anim_open for
    * anything that has no video stream to adopt.  Leaving it unset
    * left that call reading uninitialised malloc bytes, so the open
    * saw either an empty string or garbage and returned without ever
    * looking at the file - the static texture uploaded and nothing
    * ever animated.
    *
    * Only this entry point was affected; gfx_thumbnail_request fills
    * the same field for playlist entries, which is why animation
    * worked there and not in the file browser.  Animated WEBP and
    * APNG never adopt a stream, so they never animated here at all;
    * WEBM and MP4 animated only when the still decode happened to
    * leave an adoptable stream behind, which is why the larger ones
    * stopped. */
   thumbnail_tag->thumbnail = thumbnail;
   thumbnail_tag->list_id   = p_gfx_thumb->list_id;
   thumbnail_tag->upscale_threshold = gfx_thumbnail_upscale_threshold;
   thumbnail_tag->park      = gfx_thumb_parking;
   thumbnail_tag->parked    = NULL;
   thumbnail_tag->still_webp = still_webp;

   if (gfx_thumbnail_push_single(thumbnail_tag))
   {
      /* Same as gfx_thumbnail_request: the tag is the task's from the
       * push on and may already be freed by its callback. */
      thumbnail->list_id = p_gfx_thumb->list_id;
      GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
   }
}

static INLINE bool gfx_thumbnail_reset_pending_if_orphaned(gfx_thumbnail_t *thumbnail)
{
   if (thumbnail->list_id == gfx_thumb_st.list_id)
      return false;

   /* PENDING with nothing behind it: the load was superseded, and
    * gfx_thumbnail_handle_upload deliberately refuses to touch a
    * thumbnail through a stale tag (the pointer may be dead by then),
    * so nothing else will ever clear this.  Left alone the entry stays
    * blank for as long as it remains on screen. */
   gfx_thumbnail_reset(thumbnail);
   return true;
}

bool gfx_thumbnail_reset_if_orphaned(gfx_thumbnail_t *thumbnail)
{
   return thumbnail && GFX_THUMB_STATUS_LOAD(&thumbnail->status)
         == GFX_THUMBNAIL_STATUS_PENDING
         && gfx_thumbnail_reset_pending_if_orphaned(thumbnail);
}

void gfx_thumbnail_take_still(gfx_thumbnail_t *dest, gfx_thumbnail_t *source)
{
   if (dest == source || GFX_THUMB_STATUS_LOAD(&source->status) != GFX_THUMBNAIL_STATUS_AVAILABLE
         || !source->texture || !source->anim_surface || source == gfx_thumb_live
         || GFX_WEB_MOVIE(source) || source->anim || source->anim_player || source->music_player || source->dvd_player)
      return;

   /* Only the completed surface changes owners. Requests and animation
    * callbacks stay bound to the original slot. */
   gfx_thumbnail_reset(dest);
   dest->anim_surface = source->anim_surface;
   source->anim_surface = NULL;
   dest->document = source->document;
   dest->document_page = source->document_page;
   source->document = NULL;
   dest->texture = source->texture;
   dest->dims = source->dims;
   dest->flags = source->flags & (GFX_THUMB_FLAG_TURNS | GFX_THUMB_FLAG_CORE_ASPECT);
   dest->alpha = 1.0f;
   retro_atomic_store_release_int(&dest->display_aspect,
         retro_atomic_load_acquire_int(&source->display_aspect));
   gfx_thumbnail_reset(source);
   GFX_THUMB_STATUS_STORE(&dest->status, GFX_THUMBNAIL_STATUS_AVAILABLE);
}

/* Resets (and free()s the current texture of) the
 * specified thumbnail */
void gfx_thumbnail_reset(gfx_thumbnail_t *thumbnail)
{
#if defined(__EMSCRIPTEN__) && defined(HAVE_NETWORKING)
   if (thumbnail && thumbnail->web_movie)
   {
      gfx_web_movie_close(thumbnail);
   }
#endif
   if (!thumbnail)
      return;

#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (thumbnail->music_player)
   {
      gfx_music_player_close((gfx_music_player_t*)thumbnail->music_player);
      thumbnail->music_player = NULL;
   }
#endif

#ifdef HAVE_MENU
   gfx_spread_cancel(&thumbnail->spread_job);
   rpdf_close(thumbnail->document);
   thumbnail->document = NULL;
   thumbnail->document_page = 0;
   gfx_spread_close(thumbnail->reader); thumbnail->reader=NULL;
   thumbnail->spread=false;
   thumbnail->clipboard_image = false;
#endif
   /* A live source ends with its thumbnail. */
   if (thumbnail == gfx_thumb_live)
   {
      gfx_thumbnail_live_end_t end = gfx_thumb_live_end;
      void *user                   = gfx_thumb_live_user;
      gfx_thumb_live               = NULL;
      gfx_thumb_live_end           = NULL;
      gfx_thumb_live_user          = NULL;
      if (end)
         end(user);
   }

   /* Release any animation state (decoder + file buffer) */
   gfx_thumbnail_anim_close(thumbnail);

   /* The texture goes with the surface, which also outlives any
    * image of it still on its way to the video thread */
   if (thumbnail->anim_surface)
   {
      gfx_surface_free((gfx_surface_t*)thumbnail->anim_surface);
      thumbnail->anim_surface = NULL;
   }

   /* Ensure any 'fade in' animation is killed */
   if (thumbnail->flags & GFX_THUMB_FLAG_FADE_ACTIVE)
   {
      uintptr_t tag = (uintptr_t)&thumbnail->alpha;
      gfx_animation_kill_by_tag(&tag);
   }

   /* Reset all parameters. Uploads still on their way to the video
    * thread learn on delivery that this reset happened. */
   GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_UNKNOWN);
   thumbnail->texture     = 0;
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (thumbnail->music_gpu)
   {
      gfx_music_gpu_retire((gfx_music_gpu_t*)thumbnail->music_gpu);
      thumbnail->music_gpu = NULL;
   }
#endif
   thumbnail->http_movie  = false;
   thumbnail->file_hash   = 0;
   retro_atomic_store_release_int(&thumbnail->display_aspect, 0);
   thumbnail->dims        = 0;
   thumbnail->alpha       = 0.0f;
   thumbnail->delay_timer = 0.0f;
   thumbnail->flags       = 0;
}

/* Stream processing */

/* One acquire load for settled artwork and blank slots. A pending
 * request may be reset here or have its image parked during upload,
 * so only that case needs a fresh status before advancing the timer. */
static INLINE bool gfx_thumbnail_stream_unknown(gfx_thumbnail_t *thumbnail)
{
   enum gfx_thumbnail_status status = GFX_THUMB_STATUS_LOAD(&thumbnail->status);
   if (status == GFX_THUMBNAIL_STATUS_PENDING)
   {
      gfx_thumbnail_reset_pending_if_orphaned(thumbnail);
      status = GFX_THUMB_STATUS_LOAD(&thumbnail->status);
   }
   return status == GFX_THUMBNAIL_STATUS_UNKNOWN;
}

/* Requests loading of the specified thumbnail via
 * the stream interface
 * - Must be called on each frame for the duration
 *   that specified thumbnail is on-screen
 * - Actual load request is deferred by currently
 *   set stream delay
 * - Function becomes a no-op once load request is
 *   made
 * - Thumbnails loaded via this function must be
 *   deleted manually via gfx_thumbnail_reset()
 *   when they move off-screen
 * NOTE 1: Must be called *after* gfx_thumbnail_set_system()
 *         and gfx_thumbnail_set_content*()
 * NOTE 2: 'playlist' and 'idx' are only required here for
 *         on-demand thumbnail download support
 *         (an annoyance...)
 * NOTE 3: This function is intended for use in situations
 *         where each menu entry has a *single* thumbnail.
 *         If each entry has two thumbnails, use
 *         gfx_thumbnail_request_streams() for improved
 *         performance */
void gfx_thumbnail_request_stream(
      gfx_thumbnail_path_data_t *path_data,
      gfx_animation_t *p_anim,
      enum gfx_thumbnail_id thumbnail_id,
      playlist_t *playlist, size_t idx,
      gfx_thumbnail_t *thumbnail,
      unsigned gfx_thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;

   if (!thumbnail)
      return;

   if (!gfx_thumbnail_stream_unknown(thumbnail))
      return;

   /* Check if stream delay timer has elapsed */
   thumbnail->delay_timer += p_anim->delta_time;

   if (thumbnail->delay_timer > p_gfx_thumb->stream_delay)
   {
      /* Sanity check */
      if (!path_data)
      {
         /* No path information
          * > Reset thumbnail and set missing status
          *   to prevent repeated load attempts */
         gfx_thumbnail_reset(thumbnail);
         GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);
         thumbnail->alpha  = 1.0f;
         return;
      }

      /* Request image load */
      gfx_thumbnail_request(
            path_data, thumbnail_id, playlist, idx, thumbnail,
            gfx_thumbnail_upscale_threshold,
            network_on_demand_thumbnails);
   }
}

/* Requests loading of the specified thumbnails via
 * the stream interface
 * - Must be called on each frame for the duration
 *   that specified thumbnails are on-screen
 * - Actual load request is deferred by currently
 *   set stream delay
 * - Function becomes a no-op once load request is
 *   made
 * - Thumbnails loaded via this function must be
 *   deleted manually via gfx_thumbnail_reset()
 *   when they move off-screen
 * NOTE 1: Must be called *after* gfx_thumbnail_set_system()
 *         and gfx_thumbnail_set_content*()
 * NOTE 2: 'playlist' and 'idx' are only required here for
 *         on-demand thumbnail download support
 *         (an annoyance...)
 * NOTE 3: This function is intended for use in situations
 *         where each menu entry has *two* thumbnails.
 *         If each entry only has a single thumbnail, use
 *         gfx_thumbnail_request_stream() for improved
 *         performance */
void gfx_thumbnail_request_streams(
      gfx_thumbnail_path_data_t *path_data,
      gfx_animation_t *p_anim,
      playlist_t *playlist, size_t idx,
      gfx_thumbnail_t *right_thumbnail,
      gfx_thumbnail_t *left_thumbnail,
      unsigned gfx_thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   bool process_r = false;
   bool process_l = false;

   if (!right_thumbnail || !left_thumbnail)
      return;

   process_r = gfx_thumbnail_stream_unknown(right_thumbnail);
   process_l = gfx_thumbnail_stream_unknown(left_thumbnail);

   if (process_r || process_l)
   {
      /* Check if stream delay timer has elapsed */
      gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;
      float delta_time                   = p_anim->delta_time;
      bool request_r                     = false;
      bool request_l                     = false;

      if (process_r)
      {
         right_thumbnail->delay_timer += delta_time;
         request_r                     =
               (right_thumbnail->delay_timer > p_gfx_thumb->stream_delay);
      }

      if (process_l)
      {
         left_thumbnail->delay_timer  += delta_time;
         request_l                     =
               (left_thumbnail->delay_timer > p_gfx_thumb->stream_delay);
      }

      /* Check if one or more thumbnails should be requested */
      if (request_r || request_l)
      {
         /* Sanity check */
         if (!path_data)
         {
            /* No path information
             * > Reset thumbnail and set missing status
             *   to prevent repeated load attempts */
            if (request_r)
            {
               gfx_thumbnail_reset(right_thumbnail);
               GFX_THUMB_STATUS_STORE(&right_thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);
               right_thumbnail->alpha  = 1.0f;
            }

            if (request_l)
            {
               gfx_thumbnail_reset(left_thumbnail);
               GFX_THUMB_STATUS_STORE(&left_thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);
               left_thumbnail->alpha   = 1.0f;
            }

            return;
         }

         /* Request image load */
         if (request_r)
            gfx_thumbnail_request(
                  path_data, GFX_THUMBNAIL_RIGHT, playlist, idx, right_thumbnail,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);

         if (request_l)
            gfx_thumbnail_request(
                  path_data, GFX_THUMBNAIL_LEFT, playlist, idx, left_thumbnail,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);
      }
   }
}

/* Handles streaming of the specified thumbnail as it moves
 * on/off screen
 * - Must be called each frame for every on-screen entry
 * - Must be called once for each entry as it moves off-screen
 *   (or can be called each frame - overheads are small)
 * NOTE 1: Must be called *after* gfx_thumbnail_set_system()
 * NOTE 2: This function calls gfx_thumbnail_set_content*()
 * NOTE 3: This function is intended for use in situations
 *         where each menu entry has a *single* thumbnail.
 *         If each entry has two thumbnails, use
 *         gfx_thumbnail_process_streams() for improved
 *         performance */
void gfx_thumbnail_process_stream(
      gfx_thumbnail_path_data_t *path_data,
      gfx_animation_t *p_anim,
      enum gfx_thumbnail_id thumbnail_id,
      playlist_t *playlist, size_t idx,
      gfx_thumbnail_t *thumbnail,
      bool on_screen,
      unsigned gfx_thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   if (!thumbnail)
      return;

   if (on_screen)
   {
      if (gfx_thumbnail_stream_unknown(thumbnail))
      {
         gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;

         /* Check if stream delay timer has elapsed */
         thumbnail->delay_timer += p_anim->delta_time;

         if (thumbnail->delay_timer > p_gfx_thumb->stream_delay)
         {
            /* Update thumbnail content */
            if (   !path_data
                || !playlist
                || !gfx_thumbnail_set_content_playlist(path_data, playlist, idx))
            {
               /* Content is invalid
                * > Reset thumbnail and set missing status */
               gfx_thumbnail_reset(thumbnail);
               GFX_THUMB_STATUS_STORE(&thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);
               thumbnail->alpha  = 1.0f;
               return;
            }

            /* Request image load */
            gfx_thumbnail_request(
                  path_data, thumbnail_id, playlist, idx, thumbnail,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);
         }
      }
   }
   else
   {
      /* Entry is off-screen
       * > If status is GFX_THUMBNAIL_STATUS_UNKNOWN,
       *   thumbnail is already in a blank state - but we
       *   must ensure that delay timer is set to zero */
      if (GFX_THUMB_STATUS_LOAD(&thumbnail->status) == GFX_THUMBNAIL_STATUS_UNKNOWN)
         thumbnail->delay_timer = 0.0f;
      /* In all other cases, reset thumbnail */
      else
         gfx_thumbnail_reset(thumbnail);
   }
}

/* Handles streaming of the specified thumbnails as they move
 * on/off screen
 * - Must be called each frame for every on-screen entry
 * - Must be called once for each entry as it moves off-screen
 *   (or can be called each frame - overheads are small)
 * NOTE 1: Must be called *after* gfx_thumbnail_set_system()
 * NOTE 2: This function calls gfx_thumbnail_set_content*()
 * NOTE 3: This function is intended for use in situations
 *         where each menu entry has *two* thumbnails.
 *         If each entry only has a single thumbnail, use
 *         gfx_thumbnail_process_stream() for improved
 *         performance */
void gfx_thumbnail_process_streams(
      gfx_thumbnail_path_data_t *path_data,
      gfx_animation_t *p_anim,
      playlist_t *playlist, size_t idx,
      gfx_thumbnail_t *right_thumbnail,
      gfx_thumbnail_t *left_thumbnail,
      bool on_screen,
      unsigned gfx_thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   if (!right_thumbnail || !left_thumbnail)
      return;

   if (on_screen)
   {
      bool process_r = gfx_thumbnail_stream_unknown(right_thumbnail);
      bool process_l = gfx_thumbnail_stream_unknown(left_thumbnail);

      if (process_r || process_l)
      {
         /* Check if stream delay timer has elapsed */
         gfx_thumbnail_state_t *p_gfx_thumb = &gfx_thumb_st;
         float delta_time                   = p_anim->delta_time;
         bool request_r                     = false;
         bool request_l                     = false;

         if (process_r)
         {
            right_thumbnail->delay_timer += delta_time;
            request_r                     =
                  (right_thumbnail->delay_timer > p_gfx_thumb->stream_delay);
         }

         if (process_l)
         {
            left_thumbnail->delay_timer  += delta_time;
            request_l                     =
                  (left_thumbnail->delay_timer > p_gfx_thumb->stream_delay);
         }

         /* Check if one or more thumbnails should be requested */
         if (request_r || request_l)
         {
            /* Update thumbnail content */
            if (   !path_data
                || !playlist
                || !gfx_thumbnail_set_content_playlist(path_data, playlist, idx))
            {
               /* Content is invalid
                * > Reset thumbnail and set missing status */
               if (request_r)
               {
                  gfx_thumbnail_reset(right_thumbnail);
                  GFX_THUMB_STATUS_STORE(&right_thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);
                  right_thumbnail->alpha  = 1.0f;
               }

               if (request_l)
               {
                  gfx_thumbnail_reset(left_thumbnail);
                  GFX_THUMB_STATUS_STORE(&left_thumbnail->status, GFX_THUMBNAIL_STATUS_MISSING);
                  left_thumbnail->alpha   = 1.0f;
               }

               return;
            }

            /* Request image load */
            if (request_r)
               gfx_thumbnail_request(
                     path_data, GFX_THUMBNAIL_RIGHT, playlist, idx, right_thumbnail,
                     gfx_thumbnail_upscale_threshold,
                     network_on_demand_thumbnails);

            if (request_l)
               gfx_thumbnail_request(
                     path_data, GFX_THUMBNAIL_LEFT, playlist, idx, left_thumbnail,
                     gfx_thumbnail_upscale_threshold,
                     network_on_demand_thumbnails);
         }
      }
   }
   else
   {
      /* Entry is off-screen
       * > If status is GFX_THUMBNAIL_STATUS_UNKNOWN,
       *   thumbnail is already in a blank state - but we
       *   must ensure that delay timer is set to zero
       * > In all other cases, reset thumbnail */
      if (GFX_THUMB_STATUS_LOAD(&right_thumbnail->status) == GFX_THUMBNAIL_STATUS_UNKNOWN)
         right_thumbnail->delay_timer = 0.0f;
      else
         gfx_thumbnail_reset(right_thumbnail);

      if (GFX_THUMB_STATUS_LOAD(&left_thumbnail->status) == GFX_THUMBNAIL_STATUS_UNKNOWN)
         left_thumbnail->delay_timer = 0.0f;
      else
         gfx_thumbnail_reset(left_thumbnail);
   }
}

/* Thumbnail rendering */

/* Fit the same snapshot used for drawing without rereading the live
 * thumbnail or constructing a second thumbnail with atomic fields. */
static void gfx_thumbnail_fit(unsigned thumb_dims, unsigned display_aspect,
      uint8_t flags, unsigned dims, float scale_factor,
      float *draw_width, float *draw_height)
{
   float width                    = (float)VIDEO_SCALE_W(dims);
   float height                   = (float)VIDEO_SCALE_H(dims);
   float thumb_w, thumb_h, dw, dh;
   float thumbnail_aspect;
   /* thumbnail_aspect / core_aspect: 1 when the core's aspect is not
    * applied, which leaves the sizes below as they are. */
   float core_ratio               = 1.0f;

   /* Sanity check */
   if (   (width  < 1.0f)
       || (height < 1.0f)
       || (VIDEO_SCALE_W(thumb_dims) < 1)
       || (VIDEO_SCALE_H(thumb_dims) < 1))
   {
      *draw_width  = 0.0f;
      *draw_height = 0.0f;
      return;
   }

   /* Account for display/thumbnail/core aspect ratio
    * differences */
   thumb_w          = (float)VIDEO_SCALE_W(thumb_dims);
   thumb_h          = (float)VIDEO_SCALE_H(thumb_dims);
   if (display_aspect) thumb_w = thumb_h * display_aspect / 65536.0f;
   thumbnail_aspect = thumb_w / thumb_h;
   if (!display_aspect && (flags & GFX_THUMB_FLAG_CORE_ASPECT))
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      core_ratio    = (video_st && video_st->av_info.geometry.aspect_ratio > 0)
         ? thumbnail_aspect / video_st->av_info.geometry.aspect_ratio
         : 1.0f;
   }

   if (thumbnail_aspect > width / height)
   {
      dw = width;
      dh = thumb_h * (dw / thumb_w) * core_ratio;
      if ((flags & GFX_THUMB_FLAG_CORE_ASPECT) && dh > height)
      {
         dh = height;
         dw = thumb_w * (dh / thumb_h) / core_ratio;
      }
   }
   else
   {
      dh = height;
      dw = thumb_w * (dh / thumb_h) / core_ratio;
   }

   /* Final overwidth check */
   if (dw > width)
   {
      dw = width;
      dh = thumb_h * (dw / thumb_w) * core_ratio;
   }

   /* Account for scale factor
    * > Side note: We cannot use the gfx_display_ctx_draw_t
    *   'scale_factor' parameter for scaling thumbnails,
    *   since this clips off any part of the expanded image
    *   that extends beyond the bounding box. But even if
    *   it didn't, we can't get real screen dimensions
    *   without scaling manually... */
   *draw_width  = dw * scale_factor;
   *draw_height = dh * scale_factor;
}

/* Determines the actual screen dimensions of a
 * thumbnail when centred with aspect correct
 * scaling within a rectangle of (width x height) */
void gfx_thumbnail_get_draw_dimensions(
      gfx_thumbnail_t *thumbnail,
      unsigned dims, float scale_factor,
      float *draw_width, float *draw_height)
{
   if (!thumbnail)
   {
      *draw_width  = 0.0f;
      *draw_height = 0.0f;
      return;
   }

   gfx_thumbnail_fit(thumbnail->dims,
         (unsigned)retro_atomic_load_acquire_int(&thumbnail->display_aspect),
         thumbnail->flags, dims, scale_factor, draw_width, draw_height);
}

/* Only plain quads need the driver MVP. Borrow it for the thumbnail
 * and its shadow, leaving turned strips and shader draws independent. */
static INLINE void *gfx_thumbnail_quad_mvp(
      gfx_display_ctx_driver_t *ctx, void *userdata)
{
   if (!ctx->handles_transform && ctx->get_default_mvp)
      return ctx->get_default_mvp(userdata);
   return NULL;
}

/* One strip across the fitted texture. Mirror a quarter circle at both
 * ends, keeping UVs linear across the entire image, including rotations. */
static void gfx_thumbnail_round_strip(gfx_display_ctx_driver_t *ctx,
      gfx_display_ctx_draw_t *draw, void *userdata, unsigned video_dims,
      unsigned radius, unsigned turns, float alpha)
{
   /* Eight segments per quarter. The solid strip ends at the top
    * right. Repeat that vertex to join a one-pixel alpha fringe
    * around the perimeter without another draw or a shared buffer. */
   enum { steps = 8, side = 2 * (steps + 1), body = 2 * side,
          count = body + 2 * (body + 1) };
   static const float arc[steps + 1] = {
      0.0f, 0.19509032f, 0.38268343f, 0.55557023f, 0.70710678f,
      0.83146961f, 0.92387953f, 0.98078528f, 1.0f
   };
   float vertex[2 * count], uv[2 * count], color[4 * count];
   float w = VIDEO_SCALE_W(draw->dims), h = VIDEO_SCALE_H(draw->dims);
   float r = MIN((float)radius, MIN(w,h)*0.25f);
   float sx = 1.0f / VIDEO_SCALE_W(video_dims);
   float sy = 1.0f / VIDEO_SCALE_H(video_dims);
   float iw = 1.0f/w, ih = 1.0f/h;
   unsigned i;
   for (i = 0; i < count; i++)
   {
      unsigned index = i;
      unsigned k;
      bool outer = i >= body && (i & 1);
      float extent = outer ? r + 0.5f : r - 0.5f;
      float x, y, u, v;
      if (i >= body)
      {
         /* Walk down the left edge, then back up the right edge. */
         unsigned pair = (i - body) / 2;
         index = !pair ? body - 1 : pair <= side
               ? 2 * (side - pair) : 2 * (pair - side) - 1;
      }
      k = index < side ? index / 2 : (body - 1 - index) / 2;
      x = r - extent * arc[k];
      y = r - extent * arc[steps - k];
      if (index & 1) x = w - x;
      if (index >= side) y = h - y;
      vertex[2*i]   = (VIDEO_POS_X(draw->pos)+x)*sx;
      vertex[2*i+1] = (VIDEO_POS_Y(draw->pos)+y)*sy;
      u = MAX(0.0f, MIN(1.0f, x*iw));
      v = MAX(0.0f, MIN(1.0f, y*ih));
      switch (turns)
      {
         case 1: uv[2*i] = 1-v; uv[2*i+1] = 1-u; break;
         case 2: uv[2*i] = 1-u; uv[2*i+1] = v;   break;
         case 3: uv[2*i] = v;   uv[2*i+1] = u;   break;
         default:uv[2*i] = u;   uv[2*i+1] = 1-v; break;
      }
      color[4*i] = color[4*i+1] = color[4*i+2] = 1.0f;
      color[4*i+3] = outer ? 0.0f : alpha;
   }
   draw->coords->vertices = count;
   draw->coords->vertex = vertex;
   draw->coords->tex_coord = uv;
   draw->coords->color = color;
   draw->pos = VIDEO_POS_PACK(0,0);
   draw->dims = video_dims;
   gfx_display_draw(ctx, draw, userdata, video_dims);
}

static void gfx_thumbnail_draw_internal(
      void *userdata,
      unsigned video_dims,
      gfx_thumbnail_t *thumbnail,
      float x, float y, unsigned dims,
      enum gfx_thumbnail_alignment alignment,
      float alpha, float scale_factor,
      gfx_thumbnail_shadow_t *shadow, bool shader, bool opaque, unsigned radius,
      const gfx_media_view_t *view)
{
   unsigned video_width              = VIDEO_SCALE_W(video_dims);
   unsigned video_height             = VIDEO_SCALE_H(video_dims);
   unsigned width                    = VIDEO_SCALE_W(dims);
   unsigned height                   = VIDEO_SCALE_H(dims);
   gfx_display_t            *p_disp  = disp_get_ptr();
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
   /* Sanity check */
   if (
            !thumbnail
         || !dispctx
         || (width         < 1)
         || (height        < 1)
         || (alpha        <= 0.0f)
         || (scale_factor <= 0.0f)
      )
      return;

   /* Only draw thumbnail if it is available...
    * > Acquire-load pairs with release-store in
    *   gfx_thumbnail_handle_upload() to ensure
    *   texture/width/height are visible when we
    *   read AVAILABLE */
   if (GFX_THUMB_STATUS_LOAD(&thumbnail->status) == GFX_THUMBNAIL_STATUS_AVAILABLE)
   {
      gfx_display_ctx_draw_t draw;
      struct video_coords coords;
      float draw_width;
      float draw_height;
      float draw_x;
      float draw_y;

      /* Snapshot fields â€” read once, use local copies for the
       * remainder of this draw call.  The main thread may update
       * the live struct concurrently (upload callback, reset, or
       * animation tick on alpha), but these locals are stable. */
      uintptr_t thumb_texture = thumbnail->texture;
      unsigned thumb_dims = thumbnail->dims;
      unsigned thumb_aspect = (unsigned)retro_atomic_load_acquire_int(
            &thumbnail->display_aspect);
      uint8_t thumb_flags = thumbnail->flags;
      bool own_blend = !p_disp->blend_on;
      float thumbnail_alpha = opaque ? 1.0f : thumbnail->alpha * alpha;
      static const float white[16] = COLOR_HEX_TO_FLOAT(0xffffff, 1.0f);
      float tint[16];

      if (thumbnail_alpha <= 0.0f)
         return;

      gfx_thumbnail_fit(thumb_dims, thumb_aspect, thumb_flags,
            dims, scale_factor, &draw_width, &draw_height);

      /* Pan using the same fitted dimensions and aspect snapshot as the draw. */
      if (view)
      {
         if (draw_width > width)
            x += view->pan_x * (draw_width - width) * 0.5f;
         if (draw_height > height)
            y += view->pan_y * (draw_height - height) * 0.5f;
      }

      /* Tile grids and XMB already blend the surrounding icons. */
      if (own_blend)
         gfx_display_blend_begin(dispctx, userdata);

      /* Configure draw object
       * > Note: Colour, width/height and position must
       *   be set *after* drawing any shadow effects */
      coords.vertices      = 4;
      coords.vertex        = NULL;
      coords.tex_coord     = NULL;
      coords.lut_tex_coord = NULL;

      draw.scale_factor    = 1.0f;
      draw.rotation        = 0.0f;
      draw.coords          = &coords;
      draw.matrix_data     = NULL;
      draw.texture         = thumb_texture;
      draw.pipeline_id     = 0;
      draw.effect          = NULL;

      /* Set thumbnail alignment within bounding box */
      switch (alignment)
      {
         case GFX_THUMBNAIL_ALIGN_TOP:
            /* Centred horizontally */
            draw_x = x + ((float)width - draw_width) / 2.0f;
            /* Drawn at top of bounding box */
            draw_y = (float)video_height - y - draw_height;
            break;
         case GFX_THUMBNAIL_ALIGN_BOTTOM:
            /* Centred horizontally */
            draw_x = x + ((float)width - draw_width) / 2.0f;
            /* Drawn at bottom of bounding box */
            draw_y = (float)video_height - y - (float)height;
            break;
         case GFX_THUMBNAIL_ALIGN_LEFT:
            /* Drawn at left side of bounding box */
            draw_x = x;
            /* Centred vertically */
            draw_y = (float)video_height - y - draw_height - ((float)height - draw_height) / 2.0f;
            break;
         case GFX_THUMBNAIL_ALIGN_RIGHT:
            /* Drawn at right side of bounding box */
            draw_x = x + (float)width - draw_width;
            /* Centred vertically */
            draw_y = (float)video_height - y - draw_height - ((float)height - draw_height) / 2.0f;
            break;
         case GFX_THUMBNAIL_ALIGN_CENTRE:
         default:
            /* Centred both horizontally and vertically */
            draw_x = x + ((float)width - draw_width) / 2.0f;
            draw_y = (float)video_height - y - draw_height - ((float)height - draw_height) / 2.0f;
            break;
      }

      /* Draw shadow effect, if required */
      if (shadow)
      {
         /* Sanity check */
         if (     (shadow->type != GFX_THUMBNAIL_SHADOW_NONE)
               && (shadow->alpha > 0.0f))
         {
            float shadow_width;
            float shadow_height;
            float shadow_x;
            float shadow_y;
            float shadow_alpha     = thumbnail_alpha;

            /* Set shadow opacity */
            if (shadow->alpha < 1.0f)
               shadow_alpha *= shadow->alpha;

            memset(tint, 0, sizeof(tint));
            gfx_display_set_alpha(tint, shadow_alpha);

            /* Configure shadow based on effect type
             * > Not using a switch() here, since we've
             *   already eliminated GFX_THUMBNAIL_SHADOW_NONE */
            if (shadow->type == GFX_THUMBNAIL_SHADOW_OUTLINE)
            {
               shadow_width  = draw_width  + (float)(shadow->outline.width * 2);
               shadow_height = draw_height + (float)(shadow->outline.width * 2);
               shadow_x      = draw_x - (float)shadow->outline.width;
               shadow_y      = draw_y - (float)shadow->outline.width;
            }
            /* Default: GFX_THUMBNAIL_SHADOW_DROP */
            else
            {
               shadow_width  = draw_width;
               shadow_height = draw_height;
               shadow_x      = draw_x + shadow->drop.x_offset;
               shadow_y      = draw_y - shadow->drop.y_offset;
            }

            /* Apply shadow draw object configuration */
            coords.color = tint;
            draw.dims    = VIDEO_SCALE_PACK((unsigned)shadow_width, (unsigned)shadow_height);
            draw.pos     = VIDEO_POS_PACK(VIDEO_PX(shadow_x),
                  VIDEO_PX(shadow_y));

            /* Draw shadow */
            if (VIDEO_SCALE_H(draw.dims) > 0 && VIDEO_SCALE_W(draw.dims) > 0)
            {
               draw.matrix_data = gfx_thumbnail_quad_mvp(dispctx, userdata);
               gfx_display_draw(dispctx, &draw, userdata, video_dims);
            }
         }
      }

      /* The shadow draw has consumed its colours. Reuse its storage
       * for fades and borrow white directly at full opacity. */
      coords.color = white;
      if (thumbnail_alpha < 1.0f)
      {
         memcpy(tint, white, sizeof(tint));
         gfx_display_set_alpha(tint, thumbnail_alpha);
         coords.color = tint;
      }
      draw.dims    = VIDEO_SCALE_PACK((unsigned)draw_width, (unsigned)draw_height);
      draw.pos     = VIDEO_POS_PACK(VIDEO_PX(draw_x), VIDEO_PX(draw_y));

      /* A turned texture: the quad's corners take the texture
       * coordinates turned with it, as one strip in the order the
       * display batch sends - bottom left, bottom right, top left, top
       * right - over the whole screen */
      if (radius && dispctx->handles_vertex_strip &&
            VIDEO_SCALE_W(draw.dims) >= 16 && VIDEO_SCALE_H(draw.dims) >= 16)
         gfx_thumbnail_round_strip(dispctx, &draw, userdata, video_dims,
               radius, GFX_THUMB_TURNS(thumb_flags), thumbnail_alpha);
      else if (GFX_THUMB_TURNS(thumb_flags)
            && dispctx->handles_vertex_strip
            && VIDEO_SCALE_H(draw.dims) > 0 && VIDEO_SCALE_W(draw.dims) > 0)
      {
         /* Each corner's (u, v) by quarter turns clockwise */
         static const float turned_uv[4][8] = {
            { 0.0f, 1.0f,  1.0f, 1.0f,  0.0f, 0.0f,  1.0f, 0.0f },
            { 1.0f, 1.0f,  1.0f, 0.0f,  0.0f, 1.0f,  0.0f, 0.0f },
            { 1.0f, 0.0f,  0.0f, 0.0f,  1.0f, 1.0f,  0.0f, 1.0f },
            { 0.0f, 0.0f,  0.0f, 1.0f,  1.0f, 0.0f,  1.0f, 1.0f }
         };
         float x0 = (float)VIDEO_POS_X(draw.pos) / (float)video_width;
         float x1 = (float)(VIDEO_POS_X(draw.pos)
               + (int)VIDEO_SCALE_W(draw.dims)) / (float)video_width;
         float y0 = (float)VIDEO_POS_Y(draw.pos) / (float)video_height;
         float y1 = (float)(VIDEO_POS_Y(draw.pos)
               + (int)VIDEO_SCALE_H(draw.dims)) / (float)video_height;
         float vertex[8];
         vertex[0] = x0; vertex[1] = y0;
         vertex[2] = x1; vertex[3] = y0;
         vertex[4] = x0; vertex[5] = y1;
         vertex[6] = x1; vertex[7] = y1;
         coords.vertex    = vertex;
         coords.tex_coord = turned_uv[GFX_THUMB_TURNS(thumb_flags)];
         draw.pos         = VIDEO_POS_PACK(0, 0);
         draw.dims        = video_dims;
         draw.matrix_data = NULL;
         gfx_display_draw(dispctx, &draw, userdata, video_dims);
      }
      /* The surface owns this texture through the draw, as for a plain quad. */
      else if (VIDEO_SCALE_H(draw.dims) > 0 && VIDEO_SCALE_W(draw.dims) > 0
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
            && !gfx_music_gpu_draw(p_disp, userdata, video_dims, thumb_texture,
               draw.pos, draw.dims, thumbnail_alpha, shader)
#endif
            && !(shader && dispctx->media_shader_draw && thumbnail_alpha >= 0.9999f
               && gfx_display_draw_media_shader(dispctx, userdata, thumb_texture,
                  thumb_dims, video_dims,
                  draw.pos, draw.dims)))
      {
         if (!draw.matrix_data)
            draw.matrix_data = gfx_thumbnail_quad_mvp(dispctx, userdata);
         gfx_display_draw(dispctx, &draw, userdata, video_dims);
      }

      if (own_blend)
         gfx_display_blend_end(dispctx, userdata);
   }
}

void gfx_thumbnail_draw(void *userdata, unsigned video_dims,
      gfx_thumbnail_t *thumbnail, float x, float y, unsigned dims,
      enum gfx_thumbnail_alignment alignment, float alpha, float scale_factor,
      gfx_thumbnail_shadow_t *shadow)
{
   gfx_thumbnail_draw_internal(userdata, video_dims, thumbnail, x, y, dims,
         alignment, alpha, scale_factor, shadow, false, false, 0, NULL);
}

void gfx_thumbnail_draw_rounded(void *userdata, unsigned video_dims,
      gfx_thumbnail_t *thumbnail, float x, float y, unsigned dims, unsigned radius)
{
   gfx_thumbnail_draw_internal(userdata, video_dims, thumbnail, x, y, dims,
         GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL, false, false, radius, NULL);
}

void gfx_thumbnail_draw_game_preview(unsigned video_dims,
      int x, int y, unsigned dims)
{
   gfx_display_t *disp = disp_get_ptr();
   const gfx_game_preview_t *preview = disp->game_preview;
   float w, h;
   if (!preview)
      return;
   gfx_thumbnail_fit(preview->dims, 0, 0, dims, 1.0f, &w, &h);
   if (w < 1 || h < 1)
      return;
   x += (VIDEO_SCALE_W(dims) - (int)w) / 2;
   y += (VIDEO_SCALE_H(dims) - (int)h) / 2;
   /* Wait until the sliding panel fits inside the render target. */
   if (x < 0 || y < 0 || x + (unsigned)w > VIDEO_SCALE_W(video_dims)
         || y + (unsigned)h > VIDEO_SCALE_H(video_dims))
      return;
   gfx_display_flush_batch(disp);
   preview->draw(preview->driver, preview->chain, video_dims,
         VIDEO_POS_PACK(x, y),
         VIDEO_SCALE_PACK((unsigned)w, (unsigned)h));
}

void gfx_thumbnail_draw_shader(void *userdata, unsigned video_dims,
      gfx_thumbnail_t *thumbnail, float x, float y, unsigned dims,
      enum gfx_thumbnail_alignment alignment, float alpha, float scale_factor,
      gfx_thumbnail_shadow_t *shadow)
{
   gfx_thumbnail_draw_internal(userdata, video_dims, thumbnail, x, y, dims,
         alignment, alpha, scale_factor, shadow, true, false, 0, NULL);
}

void gfx_thumbnail_draw_media(const struct gfx_media_view *view, bool opaque,
      void *userdata, unsigned video_dims, gfx_thumbnail_t *thumbnail,
      float x, float y, unsigned dims, float alpha, gfx_thumbnail_shadow_t *shadow)
{
   gfx_thumbnail_draw_internal(userdata, video_dims, thumbnail, x, y, dims,
         GFX_THUMBNAIL_ALIGN_CENTRE, opaque ? 1.0f : alpha, gfx_media_image_scale(view),
         opaque ? NULL : shadow, true, opaque, 0, view);
}

/* Returns currently set thumbnail 'type' (Named_Snaps,
 * Named_Titles, Named_Boxarts, Named_Logos) for specified thumbnail
 * identifier (right, left) */
static const char *gfx_thumbnail_get_type(
      unsigned gfx_thumbnails,
      unsigned left_thumbnails,
      unsigned icon_thumbnails,
      gfx_thumbnail_path_data_t *path_data,
      enum gfx_thumbnail_id thumbnail_id)
{
   if (path_data)
   {
      unsigned type                 = 0;
      switch (thumbnail_id)
      {
         case GFX_THUMBNAIL_RIGHT:
            type = gfx_thumbnail_resolve_type(path_data->playlist_right_mode, gfx_thumbnails);
            break;
         case GFX_THUMBNAIL_LEFT:
            type = gfx_thumbnail_resolve_type(path_data->playlist_left_mode, left_thumbnails);
            break;
         case GFX_THUMBNAIL_ICON:
            type = gfx_thumbnail_resolve_type(path_data->playlist_icon_mode, icon_thumbnails);
            break;
         default:
            goto end;
      }

      switch (type)
      {
         case 1:
            return "Named_Snaps";
         case 2:
            return "Named_Titles";
         case 3:
            return "Named_Boxarts";
         case 4:
            return "Named_Logos";
         case 0:
         default:
            break;
      }
   }

end:
   return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF);
}

/* Apply the thumbnail repository's filename rules to a bounded stem. */
static void gfx_thumbnail_finish_content_img(char *s, size_t len, size_t stem_len)
{
   char *c = s;
   while ((c = strpbrk(c, "&*/:`\"<>?\\|")))
      *c++ = '_';
   strlcpy_lit(s + stem_len, ".png", len - stem_len);
}

static void gfx_thumbnail_copy_content_img(char *s, size_t len,
      const char *src, size_t stem_len)
{
   if (stem_len >= len)
      stem_len = len - 1;
   memcpy(s, src, stem_len);
   s[stem_len] = '\0';
   gfx_thumbnail_finish_content_img(s, len, stem_len);
}

void gfx_thumbnail_fill_content_img(char *s,
      size_t len, const char *src, bool shorten)
{
   size_t stem_len;
   if (!len)
      return;
   if (shorten)
   {
      const char *suffix = strstr(src, " (");
      if (!suffix || suffix == src)
      {
         s[0] = '\0';
         return;
      }
      stem_len = (size_t)(suffix - src);
   }
   else
      stem_len = strlen(src);
   gfx_thumbnail_copy_content_img(s, len, src, stem_len);
}

static void gfx_thumbnail_set_label_images(gfx_thumbnail_path_data_t *path_data,
      size_t label_len)
{
   const char *label  = path_data->content_label;
   const char *suffix = strstr(label, " (");
   char *short_img    = path_data->content_img_short;
   size_t len         = sizeof(path_data->content_img_short);

   /* strlcpy returns the source length even when the label was clipped. */
   gfx_thumbnail_copy_content_img(path_data->content_img,
         sizeof(path_data->content_img), label,
         MIN(label_len, sizeof(path_data->content_label) - 1));

   /* Sanitising replaces bytes in place, so the short name shares
    * the already sanitised prefix of the standard name. */
   if (suffix && suffix != label)
   {
      size_t prefix = MIN((size_t)(suffix - label), len - 1);
      memcpy(short_img, path_data->content_img, prefix);
      strlcpy_lit(short_img + prefix, ".png", len - prefix);
   }
   else
      short_img[0] = '\0';
}

/* Resets thumbnail path data
 * (blanks all internal string containers) */
void gfx_thumbnail_path_reset(gfx_thumbnail_path_data_t *path_data)
{
   if (!path_data)
      return;

   path_data->playlist_use_filename = false;
   path_data->system_len           = 0;
   path_data->system[0]            = '\0';
   path_data->content_path[0]      = '\0';
   path_data->content_label[0]     = '\0';
   path_data->content_core_name[0] = '\0';
   path_data->content_db_name[0]   = '\0';
   path_data->content_img[0]       = '\0';
   path_data->content_img_full[0]  = '\0';
   path_data->content_img_short[0] = '\0';
   path_data->right_path[0]        = '\0';
   path_data->left_path[0]         = '\0';
   path_data->icon_path[0]         = '\0';

   path_data->playlist_right_mode = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   path_data->playlist_left_mode  = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   path_data->playlist_icon_mode  = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
}

/* Initialisation */

/* Creates new thumbnail path data container.
 * Returns handle to new gfx_thumbnail_path_data_t object.
 * on success, otherwise NULL.
 * Note: Returned object must be free()d */
gfx_thumbnail_path_data_t *gfx_thumbnail_path_init(void)
{
   /* Use calloc rather than malloc.  gfx_thumbnail_path_reset()
    * resets the string buffers and the playlist_*_mode fields
    * but does NOT touch playlist_index, leaving it as garbage
    * from malloc until the first set_content_*() call.  Read
    * sites in xmb (xmb_set_title) sample
    * thumbnail_path_data->playlist_index before any setter has
    * necessarily run, then pass it to playlist_get_index() --
    * which is bounds-checked, so a garbage index just returns
    * a stale pl_entry rather than crashing, but the code is
    * latently UB and a future read site without the same defence
    * would inherit a real bug.  Zero-init via calloc closes
    * the window without churning path_reset's API. */
   gfx_thumbnail_path_data_t *path_data = (gfx_thumbnail_path_data_t*)
      calloc(1, sizeof(*path_data));
   if (!path_data)
      return NULL;

   gfx_thumbnail_path_reset(path_data);

   return path_data;
}

/* Utility Functions */

/* Returns true if specified thumbnail is enabled
 * (i.e. if 'type' is not equal to MENU_ENUM_LABEL_VALUE_OFF) */
/* The decision with the three mode settings as values: the live
 * wrapper reads them, the _cfg path passes its capture, and this
 * reads nothing. */
static bool gfx_thumbnail_is_enabled_values(
      gfx_thumbnail_path_data_t *path_data,
      enum gfx_thumbnail_id thumbnail_id,
      unsigned gfx_thumbnails,
      unsigned menu_left_thumbnails,
      unsigned menu_icon_thumbnails)
{
   if (path_data)
   {
      switch (thumbnail_id)
      {
         case GFX_THUMBNAIL_RIGHT:
            if (   path_data->playlist_right_mode 
                != PLAYLIST_THUMBNAIL_MODE_DEFAULT)
               return path_data->playlist_right_mode != PLAYLIST_THUMBNAIL_MODE_OFF;
            return gfx_thumbnails != 0;
         case GFX_THUMBNAIL_LEFT:
            if (   path_data->playlist_left_mode 
                != PLAYLIST_THUMBNAIL_MODE_DEFAULT)
               return path_data->playlist_left_mode != PLAYLIST_THUMBNAIL_MODE_OFF;
            return menu_left_thumbnails != 0;
         case GFX_THUMBNAIL_ICON:
            if (   path_data->playlist_icon_mode 
                != PLAYLIST_THUMBNAIL_MODE_DEFAULT)
                return path_data->playlist_icon_mode != PLAYLIST_THUMBNAIL_MODE_OFF;
            return menu_icon_thumbnails != 0;
         default:
            break;
      }
   }

   return false;
}

bool gfx_thumbnail_is_enabled(gfx_thumbnail_path_data_t *path_data,
      enum gfx_thumbnail_id thumbnail_id)
{
   settings_t *settings = config_get_ptr();
   return gfx_thumbnail_is_enabled_values(path_data, thumbnail_id,
         settings->uints.gfx_thumbnails,
         settings->uints.menu_left_thumbnails,
         settings->uints.menu_icon_thumbnails);
}

/* Setters */

/* Sets current 'system' (default database name).
 * Returns true if 'system' is valid.
 * If playlist is provided, extracts system-specific
 * thumbnail assignment metadata (required for accurate
 * usage of gfx_thumbnail_is_enabled())
 * > Used as a fallback when individual content lacks an
 *   associated database name */
bool gfx_thumbnail_set_system(gfx_thumbnail_path_data_t *path_data,
      const char *system, playlist_t *playlist)
{
   if (!path_data)
      return false;

   /* When system is updated, must regenerate right/left
    * thumbnail paths */
   path_data->right_path[0]       = '\0';
   path_data->left_path[0]        = '\0';

   /* 'Reset' path_data system string */
   path_data->system_len          = 0;
   path_data->system[0]           = '\0';

   /* Must also reset playlist thumbnail display modes */
   path_data->playlist_right_mode = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   path_data->playlist_left_mode  = PLAYLIST_THUMBNAIL_MODE_DEFAULT;

   if (!system || !*system)
      return false;

   /* Hack: There is only one MAME thumbnail repo,
    * so filter any input starting with 'MAME...' */
   if (strncmp(system, "MAME", 4) == 0)
      path_data->system_len = strlcpy_lit(path_data->system, "MAME", sizeof(path_data->system));
   else
      path_data->system_len = strlcpy(path_data->system, system, sizeof(path_data->system));

   /* Addendum: Now that we have per-playlist thumbnail display
    * modes, we must extract them here - otherwise
    * gfx_thumbnail_is_enabled() will go out of sync */
   if (playlist)
   {
      const char *playlist_path    = playlist_get_conf_path(playlist);

      /* Note: This is not considered an error
       * (just means that input playlist is ignored) */
      if (playlist_path && *playlist_path)
      {
         const char *playlist_file = path_basename_nocompression(playlist_path);
         /* Note: This is not considered an error
          * (just means that input playlist is ignored) */
         if (playlist_file && *playlist_file)
         {
            /* Check for history/favourites playlists */
            bool playlist_valid =
                  (string_is_equal(system, "history")
                   && string_is_equal(playlist_file, FILE_PATH_CONTENT_HISTORY))
               || (string_is_equal(system, "favorites")
                   && string_is_equal(playlist_file, FILE_PATH_CONTENT_FAVORITES));

            /* Match the clipped filename stem without staging a copy.
             * A dot before an archive delimiter belongs to the archive. */
            if (!playlist_valid)
            {
               const char *member = path_get_archive_delim(playlist_file);
               size_t n = 0, dot = NAME_MAX_LENGTH;
               while (n < NAME_MAX_LENGTH - 1 && playlist_file[n])
               {
                  if (playlist_file[n] == '.')
                     dot = n;
                  n++;
               }
               if (dot < n && (!member || member >= playlist_file + n
                        || member < playlist_file + dot))
                  n = dot;
               playlist_valid = !strncmp(playlist_file, system, n) && !system[n];
            }

            /* If we have a valid playlist, extract thumbnail modes */
            if (playlist_valid)
            {
               path_data->playlist_right_mode =
                  playlist_get_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_RIGHT);
               path_data->playlist_left_mode =
                  playlist_get_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_LEFT);
            }
         }
      }
   }

   return true;
}

/* Sets current thumbnail content according to the specified label.
 * Returns true if content is valid */
bool gfx_thumbnail_set_content(gfx_thumbnail_path_data_t *path_data, const char *label)
{
   size_t label_len;

   if (!path_data)
      return false;

   /* When content is updated, must regenerate right/left
    * thumbnail paths */
   path_data->right_path[0]        = '\0';
   path_data->left_path[0]         = '\0';

   /* 'Reset' path_data content strings */
   path_data->content_path[0]      = '\0';
   path_data->content_label[0]     = '\0';
   path_data->content_core_name[0] = '\0';
   path_data->content_db_name[0]   = '\0';
   path_data->content_img[0]       = '\0';
   path_data->content_img_full[0]  = '\0';
   path_data->content_img_short[0] = '\0';

   /* Must also reset playlist thumbnail display modes */
   path_data->playlist_right_mode  = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   path_data->playlist_left_mode   = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   path_data->playlist_index       = 0;
   path_data->playlist_use_filename = false;

   if (!label || !*label)
      return false;

   /* Cache content label */
   label_len = strlcpy(path_data->content_label,
         label, sizeof(path_data->content_label));

   /* Determine content image name */
   gfx_thumbnail_set_label_images(path_data, label_len);

   /* The fallback path can hold more of the original label than
    * content_label. Reuse the source length from strlcpy above. */
   label_len = MIN(label_len, sizeof(path_data->content_path) - 1);
   memcpy(path_data->content_path, label, label_len);
   path_data->content_path[label_len] = '\0';

   /* Redundant error check... */
   return *path_data->content_img;
}

/* Sets current thumbnail content to the specified image.
 * Returns true if content is valid */
static bool gfx_thumbnail_set_image_source(
      gfx_thumbnail_path_data_t *path_data,
      const char *img_dir, const char *img_name,
      const char *full_path)
{
   enum rarch_content_type media;
   const char *ext;
   bool compressed_dir;
   size_t label_len;

   if (!path_data)
      return false;

   /* When content is updated, must regenerate right/left
    * thumbnail paths */
   path_data->right_path[0]        = '\0';
   path_data->left_path[0]         = '\0';

   /* 'Reset' path_data content strings */
   path_data->content_path[0]      = '\0';
   path_data->content_label[0]     = '\0';
   path_data->content_core_name[0] = '\0';
   path_data->content_db_name[0]   = '\0';
   path_data->content_img[0]       = '\0';
   path_data->content_img_full[0]  = '\0';
   path_data->content_img_short[0] = '\0';

   /* Must also reset playlist thumbnail display modes */
   path_data->playlist_right_mode  = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   path_data->playlist_left_mode   = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   path_data->playlist_index       = 0;
   path_data->playlist_use_filename = false;

   if ((!full_path && (!img_dir || !*img_dir)) || (!img_name || !*img_name))
      return false;

   /* Images, and WebM/MP4 files (whose video track the thumbnail
    * pipeline decodes like an animated WebP), can serve as their own
    * thumbnail */
   ext   = path_get_extension(img_name);
   media = path_is_media_type_ext(img_name, ext);
   if (   media != RARCH_CONTENT_IMAGE
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
       && media != RARCH_CONTENT_MUSIC
#endif
       && !gfx_thumbnail_is_video(image_texture_get_type_ext(ext))
#ifdef HAVE_MENU_DVD
       && !(gfx_dvd_player_candidate(img_name)
          && !string_is_equal_noncase(ext, "iso"))
#endif
      )
      return false;

   /* Streamed media in archives keeps its content-core load path. */
   compressed_dir = !full_path && path_is_compressed_file(img_dir);
   if (media != RARCH_CONTENT_IMAGE
         && (compressed_dir || path_contains_compressed_file(
               full_path ? full_path : img_dir)))
      return false;

   /* Clip before stripping the extension, just as fill_pathname does.
    * Reuse the filename length instead of scanning the copy again. */
   label_len = strlcpy(path_data->content_img,
         img_name, sizeof(path_data->content_img));
   label_len = MIN(label_len, MIN(sizeof(path_data->content_img),
         sizeof(path_data->content_label)) - 1);
   memcpy(path_data->content_label, path_data->content_img, label_len);
   path_data->content_label[label_len] = '\0';
   path_remove_extension(path_data->content_label);

   /* Set file path */
   if (full_path)
      strlcpy(path_data->content_path, full_path, sizeof(path_data->content_path));
   else if (compressed_dir)
      fill_pathname_join_delim(path_data->content_path,
            img_dir, img_name, '#', sizeof(path_data->content_path));
   else
      fill_pathname_join_special(path_data->content_path,
            img_dir, img_name, sizeof(path_data->content_path));

   /* Thumbnail lookup requires a database name even for media
    * that provides its own preview. */
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (media == RARCH_CONTENT_MUSIC)
   {
      strlcpy_lit(path_data->content_core_name,
            "musicplayer", sizeof(path_data->content_core_name));
      strlcpy_lit(path_data->content_db_name,
            "_music_", sizeof(path_data->content_db_name));
   }
   else
#endif
   {
      strlcpy_lit(path_data->content_core_name,
            "imageviewer", sizeof(path_data->content_core_name));
      strlcpy_lit(path_data->content_db_name,
            "_images_", sizeof(path_data->content_db_name));
   }

   /* Redundant error check */
   return *path_data->content_path;
}

bool gfx_thumbnail_set_content_image(gfx_thumbnail_path_data_t *path_data,
      const char *img_dir, const char *img_name)
{
   return gfx_thumbnail_set_image_source(path_data, img_dir, img_name, NULL);
}

bool gfx_thumbnail_set_content_image_path(gfx_thumbnail_path_data_t *path_data,
      const char *path)
{
   return gfx_thumbnail_set_image_source(path_data, NULL,
         path && *path ? path_basename(path) : NULL, path);
}

/* Sets current thumbnail content to the specified playlist entry.
 * Returns true if content is valid.
 * > Note: It is always best to use playlists when setting
 *   thumbnail content, since there is no guarantee that the
 *   corresponding menu entry label will contain a useful
 *   identifier (it may be 'tainted', e.g. with the current
 *   core name). 'Real' labels should be extracted from source */
bool gfx_thumbnail_set_content_playlist(
      gfx_thumbnail_path_data_t *path_data, playlist_t *playlist, size_t idx)
{
   const char *content_path           = NULL;
   const char *content_label          = NULL;
   const char *core_name              = NULL;
   const char *db_name                = NULL;
   const struct playlist_entry *entry = NULL;

   size_t path_len, label_len;

   if (!path_data)
      return false;

   /* When content is updated, must regenerate right/left
    * thumbnail paths */
   path_data->right_path[0]           = '\0';
   path_data->left_path[0]            = '\0';

   /* 'Reset' path_data content strings */
   path_data->content_path[0]         = '\0';
   path_data->content_label[0]        = '\0';
   path_data->content_core_name[0]    = '\0';
   path_data->content_db_name[0]      = '\0';
   path_data->content_img[0]          = '\0';
   path_data->content_img_full[0]     = '\0';
   path_data->content_img_short[0]    = '\0';

   /* Must also reset playlist thumbnail display modes */
   path_data->playlist_right_mode     = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   path_data->playlist_left_mode      = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   path_data->playlist_index          = 0;
   path_data->playlist_use_filename   = false;

   /* The getter leaves entry NULL for a missing playlist or row. */
   playlist_get_index(playlist, idx, &entry);

   if (!entry)
      return false;

   path_data->playlist_use_filename =
         playlist_thumbnail_match_with_filename(playlist);
   content_path  = entry->path;
   content_label = entry->label;
   core_name     = entry->core_name;
   db_name       = entry->db_name;

   /* Content without a path is invalid by definition */
   if (!content_path || !*content_path)
      return false;

   /* Cache content path
    * (This is required for imageviewer, history and favourites content) */
   path_len = strlcpy(path_data->content_path,
            content_path, sizeof(path_data->content_path));

   /* Cache core name
    * (This is required for imageviewer content) */
   if (core_name && *core_name)
      strlcpy(path_data->content_core_name,
            core_name, sizeof(path_data->content_core_name));

   /* Get content label */
   if (content_label && *content_label)
      label_len = strlcpy(path_data->content_label,
            content_label, sizeof(path_data->content_label));
   else
      label_len = fill_pathname(path_data->content_label,
            path_basename(content_path),
            "", sizeof(path_data->content_label));

   gfx_thumbnail_set_label_images(path_data, label_len);

   /* Without a label we already used the filename. A truncated
    * cached path may have a different basename from the original. */
   if ((content_label && *content_label)
         || path_len >= sizeof(path_data->content_path)
         || sizeof(path_data->content_label) > sizeof(path_data->content_img_full))
   {
      size_t stem_len = fill_pathname(path_data->content_img_full,
            path_basename(path_data->content_path), "",
            MIN(NAME_MAX_LENGTH, sizeof(path_data->content_img_full)));
      gfx_thumbnail_finish_content_img(path_data->content_img_full,
            sizeof(path_data->content_img_full), stem_len);

      /* Distinct labels may still match after sanitising. */
      if (string_is_equal(path_data->content_img,
          path_data->content_img_full))
         path_data->content_img_full[0] = '\0';
   }


   /* Store playlist index */
   path_data->playlist_index = idx;

   /* Redundant error check... */
   if (!*path_data->content_img)
      return false;

   /* Thumbnail image name is done -> now check if
    * per-content database name is defined */
   if (!db_name || !*db_name)
      playlist_get_db_name(playlist, idx, &db_name);
   if (db_name && *db_name)
      gfx_thumbnail_system_name(path_data->content_db_name,
            sizeof(path_data->content_db_name), db_name);

   /* Playlist entry is valid -> it is now 'safe' to
    * extract any remaining playlist metadata
    * (i.e. thumbnail display modes) */
   path_data->playlist_right_mode =
         playlist_get_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_RIGHT);
   path_data->playlist_left_mode =
         playlist_get_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_LEFT);

   return true;
}

/* Updaters */

void gfx_thumbnail_dir_config_capture(gfx_thumbnail_dir_config_t *cfg)
{
   settings_t *settings        = config_get_ptr();
   strlcpy(cfg->dir_thumbnails, settings->paths.directory_thumbnails,
         sizeof(cfg->dir_thumbnails));
   cfg->playlist_use_filename  = settings->bools.playlist_use_filename;
   cfg->playlist_allow_non_png = settings->bools.playlist_allow_non_png;
   cfg->playlist_thumbnail_other_regions =
         settings->bools.playlist_thumbnail_other_regions;
   cfg->use_results            = false;
   cfg->gfx_thumbnails         = settings->uints.gfx_thumbnails;
   cfg->menu_left_thumbnails   = settings->uints.menu_left_thumbnails;
   cfg->menu_icon_thumbnails   = settings->uints.menu_icon_thumbnails;
}

/* Reuse the slot's extension for alternate formats in repository order. */
static bool gfx_thumbnail_find_alternate(char *path, char *extension,
      bool known_missing)
{
   size_t i, capacity, last = 0;
   if (!extension)
      return false;

   capacity = PATH_MAX_LENGTH - (size_t)(extension - path);
   for (i = 1; gfx_thumbnail_image_exts[i].len; i++)
   {
      size_t len = gfx_thumbnail_image_exts[i].len;
      if (len >= capacity)
         continue;
      if (known_missing)
      {
         last = i;
         continue;
      }
      memcpy(extension, gfx_thumbnail_image_exts[i].suffix, len + 1);
      if (path_is_valid(path))
         return true;
   }
   if (last)
      memcpy(extension, gfx_thumbnail_image_exts[last].suffix,
            gfx_thumbnail_image_exts[last].len + 1);
   return false;
}

static const char *gfx_thumbnail_update_path_values(
      gfx_thumbnail_path_data_t *path_data,
      enum gfx_thumbnail_id thumbnail_id,
      const gfx_thumbnail_dir_config_t *cfg, const settings_t *settings,
      enum gfx_thumbnail_lookup *lookup)
{
   /* Workers supply a snapshot. Only synchronous callers pass live settings. */
   const char *dir_thumbnails = cfg ? cfg->dir_thumbnails
                                    : settings->paths.directory_thumbnails;
   unsigned gfx_thumbnails = cfg ? cfg->gfx_thumbnails : settings->uints.gfx_thumbnails;
   unsigned menu_left_thumbnails = cfg ? cfg->menu_left_thumbnails
                                       : settings->uints.menu_left_thumbnails;
   unsigned menu_icon_thumbnails = cfg ? cfg->menu_icon_thumbnails
                                       : settings->uints.menu_icon_thumbnails;
   bool playlist_allow_non_png = cfg ? cfg->playlist_allow_non_png
                                     : settings->bools.playlist_allow_non_png;
   bool playlist_use_filename = cfg ? cfg->playlist_use_filename
                                    : settings->bools.playlist_use_filename;
   bool use_results = !cfg || cfg->use_results;
   /* History and favorites need only the final directory component. */
   char content_dir[NAME_MAX_LENGTH];
   const char *system_name       = NULL;
   char *thumbnail_path          = NULL;

   if (!path_data)
      return NULL;

   /* Determine which path we are updating... */
   switch (thumbnail_id)
   {
      case GFX_THUMBNAIL_RIGHT:
         thumbnail_path = path_data->right_path;
         break;
      case GFX_THUMBNAIL_LEFT:
         thumbnail_path = path_data->left_path;
         break;
      case GFX_THUMBNAIL_ICON:
         thumbnail_path = path_data->icon_path;
         break;
      default:
         return NULL;
   }

   /* Sundry error checking */
   if ((!dir_thumbnails || !*dir_thumbnails)
         && !string_is_equal(path_data->content_core_name, "imageviewer")
         && !string_is_equal(path_data->content_core_name, "musicplayer"))
      return NULL;

   if (!gfx_thumbnail_is_enabled_values(path_data, thumbnail_id,
         gfx_thumbnails, menu_left_thumbnails,
         menu_icon_thumbnails))
      return NULL;

   /* Generate new path */

   /* > Check path_data for empty strings */
   if (       (!*path_data->content_path)
       ||     (!*path_data->content_img)
       || (   (!*path_data->system)
           && (!*path_data->content_db_name)))
      return NULL;

   /* > Get current system */
   if (!*path_data->content_db_name)
   {
      /* If this is a content history or favorites playlist
       * then the current 'path_data->system' string is
       * meaningless. In this case, we fall back to the
       * content directory name */
      if (     memcmp(path_data->system, "history", 8) == 0
            || memcmp(path_data->system, "favorites", 10) == 0)
      {
         if (gfx_thumbnail_get_content_dir(
               path_data, content_dir, sizeof(content_dir)) == 0)
            return NULL;

         system_name = content_dir;
      }
      else
         system_name = path_data->system;
   }
   else
      system_name = path_data->content_db_name;

   /* > Special case: thumbnail for imageviewer content
    *   is the image file itself */
   if (   memcmp(system_name, "images_history", sizeof("images_history")) == 0
       || memcmp(path_data->content_core_name, "imageviewer", sizeof("imageviewer")) == 0
       || string_is_equal(path_data->content_core_name, "musicplayer"))
   {
      const char *ext = path_get_extension(path_data->content_path);
      enum rarch_content_type media = path_is_media_type_ext(
            path_data->content_path, ext);
      bool admitted = media == RARCH_CONTENT_IMAGE || media == RARCH_CONTENT_MUSIC;
      /* A WebM or MP4 file is likewise its own (animated) thumbnail.
       *
       * Where the platform can reserve address space the load opens
       * over a sliding window and commits only its head plus that
       * window, so the file's length costs nothing and only the
       * window has to be admitted - a multi-hour 4K recording
       * previews from the same budget as a ten-second clip.  The
       * whole-file cap applied here unconditionally, which refused
       * every video past GFX_THUMB_ANIM_ABS_MAX_FILE outright: the
       * path resolved empty, the thumbnail went MISSING, and no
       * decode was ever attempted.  That cap predates the windowed
       * open and had simply never been revisited.
       *
       * Without reservation support the open degrades to a whole-file
       * read, so the length-based test is still the right one there.
       * This mirrors the admission in gfx_thumbnail_anim_open. */
      if (!admitted && gfx_thumbnail_is_video(image_texture_get_type_ext(ext)))
         admitted = data_transfer_reserve_supported()
               ? gfx_anim_preview_window_admit(0)
               : gfx_anim_preview_admit(
                     (uint64_t)path_get_size(path_data->content_path), 0);
      if (!admitted)
      {
         *thumbnail_path = '\0';
         return NULL;
      }

      /* Dispatch consumes the path here or gives its task an owned tag.
       * Only explicit path updates need a persistent slot copy. */
      if (lookup)
         return path_data->content_path;
      strlcpy(thumbnail_path, path_data->content_path, PATH_MAX_LENGTH);
   }
   else
   {
      const char *type = gfx_thumbnail_get_type(gfx_thumbnails,
            menu_left_thumbnails, menu_icon_thumbnails, path_data, thumbnail_id);
      size_t dir_len, capacity;
      char *name;
      bool thumbnail_found;

      /* Keep the directory prefix in the destination. Only the name
       * changes between the label, filename, short title and stored match. */
      fill_pathname_join_special_ext(thumbnail_path, dir_thumbnails,
            system_name, type, "", DIR_MAX_LENGTH);
      dir_len  = fill_pathname_slash(thumbnail_path, PATH_MAX_LENGTH);
      name     = thumbnail_path + dir_len;
      capacity = PATH_MAX_LENGTH - dir_len;

      strlcpy(name, path_data->content_img, capacity);
      thumbnail_found = path_is_valid(thumbnail_path);
      if (!thumbnail_found && playlist_allow_non_png)
      {
         /* On demand, check a missing directory once per request instead
          * of probing every suffix for every name. Keep the PNG hit fast
          * and let explicit path updates retain their final candidate. */
         if (lookup && dir_len)
         {
            char first = *name;
            bool exists;
            *name = '\0';
            exists = path_is_directory(thumbnail_path);
            *name = first;
            if (!exists)
            {
               *lookup = GFX_THUMB_PATH_MISSING;
               return thumbnail_path;
            }
         }
         thumbnail_found = gfx_thumbnail_find_alternate(thumbnail_path,
               path_get_extension_mutable(name), false);
      }
      if (!thumbnail_found && *path_data->content_img_full)
      {
         strlcpy(name, path_data->content_img_full, capacity);
         thumbnail_found = path_is_valid(thumbnail_path)
            || (playlist_allow_non_png && gfx_thumbnail_find_alternate(
                     thumbnail_path, path_get_extension_mutable(name), false));
      }

      /* Explicit filename matching also accepts a title-only local image. */
      if (!thumbnail_found && (playlist_use_filename
               || path_data->playlist_use_filename))
      {
         const char *filename = *path_data->content_img_full
            ? path_data->content_img_full : path_data->content_img;
         const char *bracket = strstr(filename, " (");
         if (bracket && bracket != filename)
         {
            size_t title_len = bracket - filename;
            if (title_len + sizeof(".png") <= capacity)
            {
               /* The last probe only changed the suffix in this slot. */
               memcpy(name + title_len, ".png", sizeof(".png"));
               /* The untagged filename often equals the label we just
                * missed. Preserve the final suffix without probing again. */
               if (!string_is_equal(name, path_data->content_img))
                  thumbnail_found = path_is_valid(thumbnail_path)
                     || (playlist_allow_non_png && gfx_thumbnail_find_alternate(
                              thumbnail_path, name + title_len, false));
               else if (playlist_allow_non_png && !lookup)
                  gfx_thumbnail_find_alternate(thumbnail_path, name + title_len, true);
            }
            else
               *name = '\0';
         }
      }

      /* >> Then the match the thumbnail task stored for this entry */
      if (!thumbnail_found && use_results)
      {
         const char *match = gfx_thumbnail_results_lookup(
               path_data->content_path, path_data->content_label,
               system_name, gfx_thumbnail_result_type_of(type),
               playlist_allow_non_png);
         if (match && gfx_thumbnail_name_allowed(match,
                  playlist_allow_non_png))
         {
            strlcpy(name, match, capacity);
            return thumbnail_path;
         }
      }
      if (!*name)
      {
         *thumbnail_path = '\0';
         return NULL;
      }
      if (lookup)
         *lookup = thumbnail_found ? GFX_THUMB_PATH_FOUND : GFX_THUMB_PATH_MISSING;
      return thumbnail_path;
   }

   return *thumbnail_path ? thumbnail_path : NULL;
}

bool gfx_thumbnail_update_path_cfg(
      gfx_thumbnail_path_data_t *path_data,
      enum gfx_thumbnail_id thumbnail_id,
      const gfx_thumbnail_dir_config_t *cfg)
{
   return gfx_thumbnail_update_path_values(path_data, thumbnail_id, cfg, NULL, NULL)
         != NULL;
}

bool gfx_thumbnail_update_path(
      gfx_thumbnail_path_data_t *path_data,
      enum gfx_thumbnail_id thumbnail_id)
{
   return gfx_thumbnail_update_path_values(path_data, thumbnail_id,
         NULL, config_get_ptr(), NULL) != NULL;
}

/* Getters */

/* Fetches current content directory.
 * Returns true if content directory is valid. */
size_t gfx_thumbnail_get_content_dir(gfx_thumbnail_path_data_t *path_data,
      char *s, size_t len)
{
   const char *path, *end, *start;
   size_t name_len;
   if (!path_data || !*path_data->content_path)
      return 0;
   path = path_data->content_path;
   end = find_last_slash(path);
   if (!end || end == path || (size_t)(end - path + 1) >= PATH_MAX_LENGTH)
      return 0;

   /* Preserve the historical trailing NAME_MAX_LENGTH - 1 bytes for
    * a single overlong directory component. */
   start = end;
   while (start > path && (size_t)(end - start) < NAME_MAX_LENGTH - 1
         && !PATH_CHAR_IS_SLASH(start[-1]))
      start--;
   name_len = (size_t)(end - start);
   if (len)
   {
      size_t copied = MIN(name_len, len - 1);
      memmove(s, start, copied);
      s[copied] = '\0';
   }
   return name_len;
}

#ifdef HAVE_MENU
/* An extracted member lives beside the archive, under its own subfolders.
 * Both spans fit since the full entry path fits and we omit the archive
 * filename and '#'. */
static void gfx_savestate_content_dir(char *dir, size_t capacity,
      const char *path, const char *member, const char *base)
{
   if (member)
   {
      size_t prefix = member - path - 1;
      size_t folders;
      /* Blocked extraction uses the archive's own directory. */
      if (base < member)
      {
         prefix = base - path;
         memcpy(dir, path, prefix);
         dir[prefix] = '\0';
         return;
      }
      folders = base - member;
      memcpy(dir, path, prefix);
      dir[prefix] = '\0';
      prefix = path_basedir(dir);
      memcpy(dir + prefix, member, folders);
      dir[prefix + folders] = '\0';
   }
   else
      fill_pathname_basedir(dir, path, capacity);
}

/* Assemble the state name in the driver's path buffer. Ordinary playlist
 * paths can be borrowed through the directory lookup and stem append. */
static size_t gfx_savestate_playlist_path(char *out, size_t len,
      const char *entry_path, const runloop_state_t *runloop_st)
{
   settings_t *settings = config_get_ptr();
   const char *core = runloop_st->system.info.library_name;
   const char *path = entry_path;
   const char *member = NULL;
   const char *base = path_basename(path);
   const char *dot = NULL;
   const char *configured = dir_get_ptr(RARCH_DIR_SAVESTATE);
   size_t path_len = strlen(path);
   size_t capacity = MIN(len, PATH_MAX_LENGTH);
   size_t offset, stem_len;
   char *dir = out;
   char *scratch = NULL;
   bool sorted = false;
   bool need_dir;
   bool expand = *path == '~' || *path == ':'
         || path_len >= PATH_MAX_LENGTH
         || settings->bools.sort_savestates_by_content_subfolders_enable;

   /* A core that opens the archive uses its stem, even when the
    * playlist identifies a member several directories deep. */
   if (!expand && base > path && base[-1] == '#')
   {
      const char *leaf = path_basename_nocompression(base);
      if (runloop_st->system.info.block_extract)
      {
         member = base;
         dot = member - 1;
         while (dot > path && *dot != '.')
            dot--;
         base = dot;
         while (base > path && !PATH_CHAR_IS_SLASH(base[-1]))
            base--;
         /* Sorting needs the archive's parent, not the member's. */
         expand = base == path
               || (settings->bools.sort_savestates_by_content_enable
                  && strpbrk(member, "/\\"));
      }
      else
      {
         if (leaf != base)
            member = base;
         expand = !*leaf || strchr(base, '#') != NULL;
         if (settings->bools.sort_savestates_by_content_enable && !member)
         {
            /* A flat member shares the archive's parent. Relative
             * names and drive roots need the extracted path rules. */
            const char *slash = find_last_slash(path);
            expand = expand || !slash || (slash > path && slash[-1] == ':')
                  || strchr(base, '\\') != NULL;
         }
         base = leaf;
      }
   }
   if (!dot)
      dot = path_get_extension_mutable(base);
   if (dot == base)
      expand = true;

   /* Never test a truncated directory for existence. An unsorted
    * directory fits when both possible inputs fit (including "./"). */
   need_dir = capacity < PATH_MAX_LENGTH
         && (expand || capacity < 3 || path_len >= capacity
            || strlen(configured) >= capacity
            || settings->bools.sort_savestates_enable
            || settings->bools.sort_savestates_by_content_enable);
   if (expand || need_dir)
   {
      size_t count = (expand && need_dir) ? 2 : 1;
      if (!(scratch = (char*)malloc(count * PATH_MAX_LENGTH)))
         return 0;
      if (need_dir)
      {
         dir = scratch + (count - 1) * PATH_MAX_LENGTH;
         capacity = PATH_MAX_LENGTH;
      }
   }

   if (expand)
   {
      char *delim;
      fill_pathname_expand_special(scratch, entry_path, PATH_MAX_LENGTH);
      if ((delim = (char*)path_get_archive_delim(scratch)))
      {
         *delim = '\0';
         if (!runloop_st->system.info.block_extract)
         {
            path_basedir(scratch);
            fill_pathname_dir(scratch, entry_path, "", PATH_MAX_LENGTH);
         }
      }
      path_remove_extension(scratch);
      member = NULL;
      path = scratch;
      base = path_basename(path);
      dot  = NULL;
   }

   /* Use the configured folder, not the last content's redirection. */
   if (settings->bools.savestates_in_content_dir || !*configured)
      gfx_savestate_content_dir(dir, capacity, path, member, base);
   else
      strlcpy(dir, configured, capacity);

   offset = strcspn(path, "/\\");

   if (     *dir
         && core && *core
         && !string_is_equal(core, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE))
         && !(   settings->bools.sort_savestates_by_content_enable
              && offset && path[offset - 1] == ':'
              && base == path + offset + 1))
   {
      /* An extracted subfolder is relative to the archive. */
      runloop_save_sort_dir(settings, dir, capacity,
            settings->bools.sort_savestates_by_content_enable
                  ? (member && base > member ? member : path) : NULL,
            settings->bools.sort_savestates_enable ? core : NULL,
            string_is_equal(settings->arrays.sort_savestates_precedence,
               "corename-contentdir"),
            settings->bools.sort_savestates_by_content_subfolders_enable);
      sorted =    settings->bools.sort_savestates_enable
               || settings->bools.sort_savestates_by_content_enable;
   }

   /* A load creates a sorted folder; an unsorted one that is
    * missing leaves states named after the content, beside it */
   if (!sorted && !settings->bools.savestates_in_content_dir
         && *configured && !path_is_directory(dir))
      gfx_savestate_content_dir(dir, capacity, path, member, base);

   offset = *dir ? fill_pathname_slash(dir, capacity) : 0;
   stem_len = dot ? (size_t)(dot - base) : strlen(base);
   stem_len = MIN(stem_len, capacity - 1 - offset);
   memcpy(dir + offset, base, stem_len);
   offset += stem_len;
   offset += strlcpy_lit(dir + offset, ".state", capacity - offset);
   if (dir != out)
      offset = strlcpy(out, dir, len);
   else if (offset >= capacity)
      offset = capacity - 1;
   if (scratch)
      free(scratch);
   return offset;
}
#endif

/* Gets the common savestate thumbnail path. */
void gfx_savestate_thumbnail_get_path(
      char *s, size_t len,
      const char *state_name,
      int state_slot)
{
   size_t _len = 0;
#ifdef HAVE_MENU
   playlist_t *playlist = playlist_get_cached();
#endif

   if (!s || !len)
      return;

   s[0] = '\0';

#ifdef HAVE_MENU
   if (playlist)
   {
      struct menu_state *menu_st         = menu_state_get_ptr();
      runloop_state_t *runloop_st        = runloop_state_get_ptr();
      const struct playlist_entry *entry = NULL;

      if (menu_st && menu_st->driver_data && !(runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING))
         playlist_get_index(playlist, menu_st->driver_data->rpl_entry_selection_ptr, &entry);

      if (entry && *entry->path)
      {
         _len = gfx_savestate_playlist_path(s, len, entry->path, runloop_st);
         if (!_len)
            return;
      }
   }
#endif /* HAVE_MENU */

   if (!_len)
   {
      if (!state_name || !*state_name)
         return;
      _len = strlcpy(s, state_name, len);
   }

   /* The historical implementation accumulated _len from
    * strlcpy / snprintf returns and used `len - _len` as the
    * size for subsequent calls.  That pattern is NOT
    * self-bounding: strlcpy returns strlen(@src), and snprintf
    * returns the would-be length on truncation, so on any
    * truncating call _len overshoots @len, the next len-_len
    * subtraction underflows size_t to ~SIZE_MAX, and the
    * subsequent strlcpy treats the destination as essentially
    * infinite.  Reachable when state_name approaches PATH_MAX_LENGTH
    * (e.g. content loaded from a deep directory tree, since
    * runloop_st->name.savestate is sized PATH_MAX_LENGTH) and
    * the slot suffix or extension push the total past @len.
    *
    * Clamp _len after each truncation so the chain stays inside
    * the buffer instead of running off the end. */
   if (_len >= len)
      _len = len - 1;

   if (state_slot > 0)
   {
      int n = snprintf(s + _len, len - _len, "%d", state_slot);
      if (n < 0)
         return;
      _len += (size_t)n;
      if (_len >= len)
         _len = len - 1;
   }
   else if (state_slot < 0)
   {
      _len = fill_pathname_join_delim(s, s, "auto", '.', len);
      if (_len >= len)
         _len = len - 1;
   }

   strlcpy(s + _len, FILE_PATH_PNG_EXTENSION, len - _len);
}
