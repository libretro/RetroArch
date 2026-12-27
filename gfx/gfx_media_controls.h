/* Fullscreen media controls: main-thread semantic actions and pointer
 * snapshots only. Input mapping, providers and playback context belong
 * to the frontend input layer. */
#ifndef GFX_MEDIA_CONTROLS_H
#define GFX_MEDIA_CONTROLS_H
#include "gfx_thumbnail.h"
#include <retro_atomic.h>

struct gfx_anim_preview;
struct gfx_anim_preview_audio_track;

typedef struct gfx_media_rect { int x, y, w, h; } gfx_media_rect_t;
/* Stable slots independent of the playback provider's optional actions. */
enum gfx_media_slot
{
   MEDIA_SLOT_PLAY, MEDIA_SLOT_BACK, MEDIA_SLOT_FORWARD, MEDIA_SLOT_STOP,
   MEDIA_SLOT_PREVIOUS, MEDIA_SLOT_NEXT, MEDIA_SLOT_SETTINGS,
   MEDIA_SLOT_AUDIO, MEDIA_SLOT_CC, MEDIA_SLOT_SHADER,
   MEDIA_SLOT_TIMELINE, MEDIA_SLOT_CLOCK, MEDIA_SLOT_TRACK,
   MEDIA_SLOT_SHORTCUT, MEDIA_SLOT_SHORTCUT_2, MEDIA_SLOT_SHORTCUT_3,
   MEDIA_SLOT_COUNT
};
#define MEDIA_SHORTCUTS (MEDIA_SLOT_COUNT - MEDIA_SLOT_SHORTCUT)
#define MEDIA_BUTTON_CAPACITY (10 + MEDIA_SHORTCUTS)
#define MEDIA_SLOT_HIDDEN (1u << 30)
typedef struct gfx_media_layout
{
   gfx_media_rect_t panel, timeline, buttons[MEDIA_BUTTON_CAPACITY];
   gfx_media_rect_t clock, track;
   unsigned style;
   bool custom;
   int unit;
   /* Keep native indices stable for the provider's optional actions. */
   unsigned button_count, shortcut_count;
   unsigned char binding[MEDIA_SHORTCUTS];
   unsigned short interval[MEDIA_SHORTCUTS];
   bool top;
} gfx_media_layout_t;
#define GFX_MEDIA_COUNT(l) ((l).button_count + (l).shortcut_count)
#define GFX_MEDIA_BINDING(l,i) ((i) < (l).button_count ? (i) : (l).binding[(i)-(l).button_count])
#define GFX_MEDIA_INTERVAL(l,i) ((i) < (l).button_count ? 0u : (l).interval[(i)-(l).button_count])

enum gfx_media_action
{
   GFX_MEDIA_ACTIVATE, GFX_MEDIA_PREVIOUS, GFX_MEDIA_NEXT,
   GFX_MEDIA_FOCUS, GFX_MEDIA_UNFOCUS, GFX_MEDIA_STOP,
   GFX_MEDIA_SEEK_BACK, GFX_MEDIA_SEEK_FORWARD,
   GFX_MEDIA_PLAY, GFX_MEDIA_PAUSE,
   GFX_MEDIA_PREVIOUS_FILE, GFX_MEDIA_NEXT_FILE, GFX_MEDIA_SETTINGS
};
/* A framebuffer player and a texture player provide the same transport
 * interface. identity changes when their underlying session changes. */
typedef struct gfx_media_target
{
   void *user;
   const void *identity;
   bool (*state)(void *user, int64_t now, gfx_media_playback_state_t *out);
   bool (*pause)(void *user, bool paused, int64_t now);
   bool (*seek)(void *user, int64_t target_us, int64_t now);
   void *navigation_user;
   bool (*step)(void *user, int direction);
   void *settings_user;
   bool (*settings)(void *user);
   bool (*shaders)(void *user);
   bool (*chapter)(void *user, bool next);
   bool (*document_page)(void *user, bool next);
   void (*document_boundary)(void *user, bool last);
   bool (*spread)(void *user,const char *path);
   bool (*scroll_spread)(void *user,float rows);
   bool spread_active;
   bool image;
   unsigned image_dims;
   const char *source_path; /* main thread, immutable session path */
   const struct gfx_anim_preview_audio_track *audio_tracks;
   bool (*select_audio)(void *user, int index, int64_t now);
   bool (*request_audio)(void *user, int index);
   unsigned audio_track_count;
   int audio_track_index;
   unsigned directions;
   bool subtitle_tracks;
   bool docked, compact_captions, controls_top;
   unsigned placement[MEDIA_SLOT_COUNT], style;
   unsigned shortcut[MEDIA_SHORTCUTS]; /* Low four bits: action. Remaining bits: seek seconds. */
   unsigned queue_position, queue_count;
   bool (*dvd_command)(void *user, unsigned buttons);
} gfx_media_target_t;

typedef struct gfx_media_controls
{
   gfx_media_target_t target;
   gfx_media_playback_state_t playback;
   gfx_media_layout_t layout;
   int64_t last_activity, drag_us;
   int last_x, last_y, hover, press_target;
   unsigned focus, image_zoom;
   int pan_width, pan_height;
   bool pan_capture, pan_moved;
   float pan_x, pan_y; /* Fraction of available travel, -1 to +1. */
   unsigned seek_seconds, hide_seconds;
   unsigned scale_percent; /* Zero uses the original automatic sizing. */
   bool configured, subtitle_requested, subtitle_active, mouse_tip;
   bool suppress_hover;
   bool settings_preview, statusbars_hidden, external_image;
   bool visible, row_focus, held, dragging, release_inhibit;
} gfx_media_controls_t;

/* Value snapshots, including bounded text, cross to a video/render thread.
 * Single producer and single consumer. Zero-initialize once. Never reset this mailbox while a reader runs. */
typedef struct gfx_media_view
{
   gfx_media_layout_t layout;
   gfx_media_playback_state_t playback;
   int64_t drag_us;
   int64_t hover_us;
   int timeline_hover_x; /* -1 outside the seekable track */
   unsigned focus;
   unsigned seek_seconds;
   unsigned directions;
   unsigned queue_position, queue_count;
   unsigned audio_track_number;
   int hover;
   bool visible, row_focus, dragging, subtitle_tracks, button_pressed;
   bool subtitle_active, mouse_tip;
   bool compact_captions;
   bool settings_preview, audio_tracks, shaders, image, statusbars_hidden, external_image;
   bool dvd, pages, chapters, spread, spread_active;
   unsigned image_zoom;
   float pan_x, pan_y;
   char audio_language[64];
} gfx_media_view_t;

static INLINE void gfx_media_image_zoom_step(gfx_media_controls_t *c, bool zoom_in)
{
   if (zoom_in && c->image_zoom < 4)
      c->image_zoom++;
   else if (!zoom_in && c->image_zoom)
      c->image_zoom--;
   if (!c->image_zoom)
      c->pan_x = c->pan_y = 0;
}

/* Magnify the complete image or page around the centre of its viewport. */
static INLINE float gfx_media_image_scale(const gfx_media_view_t *view)
{
   return 1.0f + 0.5f * view->image_zoom;
}

/* Single writer and reader each own one slot. Only the middle slot
 * changes hands. With zero-initialized storage it starts at index 0,
 * and the private indices start at 1 and 2 (stored one-based after
 * their first exchange). The writer alone sets the pending bit. */
#define GFX_MEDIA_SLOT_PENDING 4
typedef struct gfx_media_slots
{
   retro_atomic_int_t middle;
   unsigned writer, reader;
} gfx_media_slots_t;

static INLINE unsigned gfx_media_write_slot(const gfx_media_slots_t *slots)
{
   return slots->writer ? slots->writer - 1 : 1;
}

static INLINE void gfx_media_publish_slot(gfx_media_slots_t *slots, unsigned index)
{
   int old = retro_atomic_exchange_int(&slots->middle,
         (int)index | GFX_MEDIA_SLOT_PENDING);
   slots->writer = (old & ~GFX_MEDIA_SLOT_PENDING) + 1;
}

static INLINE unsigned gfx_media_read_slot(const gfx_media_slots_t *slots)
{
   return slots->reader ? slots->reader - 1 : 2;
}

static INLINE bool gfx_media_receive_slot(gfx_media_slots_t *slots)
{
   int old;
   if (!(retro_atomic_load_acquire_int(&slots->middle) & GFX_MEDIA_SLOT_PENDING))
      return false;
   old = retro_atomic_exchange_int(&slots->middle, (int)gfx_media_read_slot(slots));
   slots->reader = (old & ~GFX_MEDIA_SLOT_PENDING) + 1;
   return true;
}

typedef struct gfx_media_mailbox
{
   gfx_media_view_t views[3];
   gfx_media_slots_t slots;
} gfx_media_mailbox_t;
RETRO_BEGIN_DECLS

unsigned gfx_media_page_directions(unsigned page, unsigned count, bool spread);

void gfx_media_controls_publish(const gfx_media_controls_t *c, gfx_media_mailbox_t *m);
bool gfx_media_controls_consume(gfx_media_mailbox_t *m, gfx_media_view_t *out);
void gfx_media_controls_audio_target(gfx_media_target_t *target,
      const struct gfx_anim_preview *session,
      bool (*select_audio)(void *user, int index, int64_t now),
      bool (*request_audio)(void *user, int index));

void gfx_media_controls_thumbnail_target(gfx_thumbnail_t *thumbnail, gfx_media_target_t *out);

void gfx_media_controls_reset(gfx_media_controls_t *c);
void gfx_media_controls_configure(gfx_media_controls_t *c,
      unsigned seek_seconds, unsigned hide_seconds);
/* Cancel held/drag state on focus loss, device loss or context reset. */
void gfx_media_controls_cancel(gfx_media_controls_t *c);
/* Discard a pending release without changing gamepad focus. */
void gfx_media_controls_cancel_pointer(gfx_media_controls_t *c);
/* Supply a zero-initialized or previously used layout. */
void gfx_media_place(gfx_media_rect_t *rect, unsigned value, int width, int height);
bool gfx_media_preview_layout(gfx_media_layout_t *layout, unsigned width,
      unsigned height, unsigned scale, bool top);
/* Reevaluate idle visibility without rebuilding the layout. */
void gfx_media_controls_visibility(gfx_media_controls_t *c, int64_t now);
bool gfx_media_controls_update(gfx_media_controls_t *c, const gfx_media_target_t *target,
      unsigned width, unsigned height, int64_t now);
bool gfx_media_controls_action(gfx_media_controls_t *c,
      enum gfx_media_action action, int64_t now);
void gfx_media_controls_pointer(gfx_media_controls_t *c, int x, int y,
      bool pressed, bool valid, int64_t now);
/* A release is consumed before the fullscreen-view/browser fallback.
 * Dragging previews locally and commits one seek on release. */
void gfx_media_controls_release(gfx_media_controls_t *c, int x, int y,
      int64_t now);

RETRO_END_DECLS

#endif
