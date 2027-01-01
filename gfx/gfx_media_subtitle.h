#ifndef GFX_MEDIA_SUBTITLE_H
#define GFX_MEDIA_SUBTITLE_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include "gfx_media_slots.h"
#include <formats/rsubtitle_ass.h>
#include <retro_common_api.h>

#define GFX_MEDIA_SUBTITLE_TEXT_SIZE 1024

typedef struct gfx_media_subtitle gfx_media_subtitle_t;
typedef struct gfx_media_subtitle_view
{
   char text[GFX_MEDIA_SUBTITLE_TEXT_SIZE];
   char track[128];
   /* Borrowed until publication. Consumers acquire through the mailbox. */
   rsubtitle_srt_t *ass;
   int64_t ass_time;
   unsigned track_count;
   unsigned alignment;
   uint32_t argb;
   bool truncated, off, discovering;
} gfx_media_subtitle_view_t;

/* One producer and one consumer. Zero-initialize once; never reset live slots. */
typedef struct gfx_media_subtitle_mailbox
{
   gfx_media_subtitle_view_t views[3];
   gfx_media_slots_t slots;
   retro_atomic_int_t ass_lock;
   rsubtitle_srt_t *ass;
   int64_t ass_time;
} gfx_media_subtitle_mailbox_t;

/* Reader-owned until the next successful receive. ASS tracks retain
 * their separate reference-counted lifetime. */
static INLINE const gfx_media_subtitle_view_t *gfx_media_subtitle_current(
      const gfx_media_subtitle_mailbox_t *mailbox)
{
   return &mailbox->views[gfx_media_read_slot(&mailbox->slots)];
}

RETRO_BEGIN_DECLS

/* Main-thread owner; loading and parsing run through the task queue. */
gfx_media_subtitle_t *gfx_media_subtitle_new(void);
void gfx_media_subtitle_free(gfx_media_subtitle_t *subtitle);
/* path belongs to the active playback session, not the browser selection.
 * Positive delay displays the cue later. No synchronous file access. */
bool gfx_media_subtitle_update(gfx_media_subtitle_t *subtitle,
      const void *identity, const char *path, int64_t position_us,
      int64_t delay_us, bool enabled);
/* Discovery leaves the current track untouched. Returns -1 on failure,
 * 0 while pending and 1 when ready. Poll status without restarting. */
int gfx_media_subtitle_discover(gfx_media_subtitle_t *subtitle);
int gfx_media_subtitle_status(const gfx_media_subtitle_t *subtitle);
/* Track numbers 1..count, with 0 reserved for the caller's localized Off.
 * Selection is applied at the next update for this playback session. */
unsigned gfx_media_subtitle_count(const gfx_media_subtitle_t *subtitle);
unsigned gfx_media_subtitle_selected(const gfx_media_subtitle_t *subtitle);
bool gfx_media_subtitle_label(const gfx_media_subtitle_t *subtitle,
      unsigned index, char *out, size_t size);
bool gfx_media_subtitle_select(gfx_media_subtitle_t *subtitle, unsigned index);
/* Cycle discovered tracks and Off; discovery starts only on demand. */
void gfx_media_subtitle_next(gfx_media_subtitle_t *subtitle);
/* Retain CPU track choice across a graphics context replacement. */
void gfx_media_subtitle_suspend(gfx_media_subtitle_t *subtitle);
bool gfx_media_subtitle_active(const gfx_media_subtitle_t *subtitle);
const gfx_media_subtitle_view_t *gfx_media_subtitle_view(
      const gfx_media_subtitle_t *subtitle);
/* Single producer: call after each changed update, or pass NULL to
 * retire the loan during a seek. Clock-only updates reuse the last view. */
void gfx_media_subtitle_publish_current(gfx_media_subtitle_mailbox_t *mailbox,
      const gfx_media_subtitle_t *subtitle);
void gfx_media_subtitle_publish(gfx_media_subtitle_mailbox_t *mailbox,
      const gfx_media_subtitle_view_t *view);
rsubtitle_srt_t *gfx_media_subtitle_acquire(gfx_media_subtitle_mailbox_t *mailbox,
      int64_t *time_us);
bool gfx_media_subtitle_consume(gfx_media_subtitle_mailbox_t *mailbox,
      gfx_media_subtitle_view_t *view);

RETRO_END_DECLS

#endif
