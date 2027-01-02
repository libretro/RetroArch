#ifndef MENU_MEDIA_CONTROLS_H
#define MENU_MEDIA_CONTROLS_H

#include "menu_driver.h"
#include "../gfx/gfx_media_controls.h"
#include "../gfx/gfx_media_subtitle.h"
#include "../gfx/gfx_display.h"

struct menu_media_queue;
struct gfx_surface;

enum menu_media_icon
{
   MEDIA_ICON_PLAY, MEDIA_ICON_PAUSE, MEDIA_ICON_BACK, MEDIA_ICON_FORWARD,
   MEDIA_ICON_STOP, MEDIA_ICON_PREVIOUS, MEDIA_ICON_NEXT, MEDIA_ICON_SETTINGS,
   MEDIA_ICON_AUDIO, MEDIA_ICON_CC, MEDIA_ICON_SHADER, MEDIA_ICON_SPREAD,
   MEDIA_ICON_BASE_COUNT,
   MEDIA_ICON_COUNT = 4 * MEDIA_ICON_BASE_COUNT
};

/* Render-thread storage. No strings borrowed from mailbox slots. */
struct menu_media_label_cache
{
   int64_t tick, duration_us;
   const font_data_t *font;
   size_t length, language_offset;
   uint32_t generation;
   int width;
   float scale, fitted_scale;
   unsigned track, seek_seconds, audio_number;
   char caption[128], seek_back[16], seek_forward[16], audio[16];
};

#define MEDIA_PICK_ROWS 7
typedef struct menu_media_pick_view
{
   gfx_media_rect_t panel;
   unsigned rows, focus;
   char label[MEDIA_PICK_ROWS + 1][128];
} menu_media_pick_view_t;

struct texture_image;
typedef struct menu_media_controls
{
   /* Only the visible page crosses to the rendering thread. */
   menu_media_pick_view_t pick_views[3];
   gfx_media_slots_t pick_slots;
   enum gfx_media_picker picker;
   const void *pick_identity;
   unsigned pick_focus, pick_count, pick_selected, pick_first;
   unsigned pick_pos, pick_revision;
   int pick_pressed;
   bool pick_wait, pick_dirty;
   gfx_media_rect_t pick_panel;
   gfx_media_playback_state_t resume;
   char *resume_path;
   /* The file a driver's own browser shows, where it keeps one apart
    * from the menu's thumbnail paths; borrowed, main thread */
   const char *picture_path;
   /* Explicitly opened artwork, borrowed from a driver's thumbnail slot. */
   gfx_thumbnail_t *artwork;
   struct menu_media_queue *queue;
   bool viewer_origin_known, viewer_opened_on_movie;
   void *settings_user;
   void (*settings_hide)(void *user);
   void (*settings_show)(void *user);
   size_t settings_depth, settings_selection;
   uintptr_t settings_parent;
   gfx_media_subtitle_t *subtitle; /* main thread */
   gfx_media_controls_t controls; /* main thread */
   gfx_media_mailbox_t mailbox;
   gfx_media_extra_buffer_t extra_buffer;
   struct menu_media_label_cache labels;
   void (*image_layout)(gfx_media_controls_t *controls, int width, int height);
   bool image_editing;
   bool native_edit_button;
   bool edit_pressed;
   unsigned content_width; /* Render thread, zero uses the full output. */
   bool animate_buttons;
   int64_t button_time;
   unsigned button_count;
   float highlight[MEDIA_BUTTON_CAPACITY], press[MEDIA_BUTTON_CAPACITY];
   unsigned pending_icon_styles; /* Main thread, one bit per style. */
   struct menu_tiles_theme *pending_quick; /* Direct video borrows the theme until context reset. */
   struct menu_tile_icon_set *pending_tiles; /* Borrowed until first browser update. */
   retro_atomic_int_t uploading_icon_styles;
   struct gfx_surface *icons[MEDIA_ICON_COUNT];
   gfx_media_subtitle_mailbox_t subtitle_mailbox;
   int64_t statusbars_activity; /* main-thread inactivity clock */
   unsigned statusbars_pointer;
   unsigned edit_header_height;
   unsigned statusbar_width, statusbar_height; /* reserved only while shown */
   bool dock_media_controls;
   int64_t tip_deadline;
   int tip_button;
   bool fullscreen, statusbars_active, statusbars_pointer_valid;
   bool statusbars_waiting_for_content;
   bool statusbars_auto_hidden; /* idle bars that a touch can reveal */
   unsigned resume_audio_track; /* demux index + 1; zero automatic */
   bool subtitle_seeking, context_reset; /* main thread */
   bool settings_open, settings_returning, settings_shaders; /* main thread */
} menu_media_controls_t;

/* Render thread only. The reader owns this slot until the next successful
 * receive. A zero-initialized mailbox supplies an empty first view. */
static INLINE const gfx_media_view_t *menu_media_view(const menu_media_controls_t *media)
{
   return &media->mailbox.views[gfx_media_read_slot(&media->mailbox.slots)];
}

bool menu_media_copy_image(menu_media_controls_t *media, struct rpdf *pdf,
      unsigned page, struct gfx_spread_reader *reader, bool clipboard,
      const struct texture_image *external);
bool menu_media_copy_thumbnail(menu_media_controls_t *media, const struct texture_image *external);


RETRO_BEGIN_DECLS

enum msg_hash_enums menu_media_tip_label(const gfx_media_view_t *view, unsigned index);
const char *menu_media_tip(const gfx_media_view_t *view, char *time_text,
      size_t capacity, int *center);

void menu_media_icons_init(menu_media_controls_t *media);
void menu_media_icons_free(menu_media_controls_t *media);
enum menu_media_icon menu_media_icon_for(const gfx_media_view_t *view, unsigned index);
uint32_t menu_media_fill(unsigned style, bool panel);
int menu_media_radius(unsigned style, const gfx_media_rect_t *r);
int menu_media_inset(int radius, int y);
/* Only the painted geometry changes. Keep seeking in the original rectangle. */
int menu_media_track_rect(gfx_media_rect_t *bar, unsigned style);
int menu_media_thumb_rect(gfx_media_rect_t *thumb, const gfx_media_rect_t *track,
      int progress, unsigned style);
double menu_media_icon_distance(unsigned icon, double x, double y);
double menu_media_wedge(double x, double y, double width, double radius, double slope);
#if defined(HAVE_RGUI) || (defined(HAVE_GFX_WIDGETS) && defined(HAVE_OVERLAY))
void menu_media_icon_rows(enum menu_media_icon icon, unsigned size, uint32_t *rows);
#endif

bool menu_media_controls_display(unsigned *dims, float *hz);
void menu_media_controls_settings_iterate(menu_media_controls_t *media);
bool menu_media_controls_settings_active(const menu_media_controls_t *media);

bool menu_media_controls_continuous(menu_media_controls_t *media, bool shown);
bool menu_media_controls_complete(menu_media_controls_t *media);
bool menu_media_controls_update(menu_media_controls_t *media,
      const gfx_media_target_t *target, unsigned width, unsigned height,
      const menu_input_pointer_t *pointer, int64_t now);
void menu_media_draw_thumbnail(const gfx_media_view_t *view, bool opaque,
      void *userdata, unsigned video_dims, gfx_thumbnail_t *thumbnail,
      float x, float y, unsigned dims, float alpha, gfx_thumbnail_shadow_t *shadow);

void menu_media_controls_thumbnail(menu_media_controls_t *media,
      gfx_thumbnail_t *primary, gfx_thumbnail_t *secondary, bool shown,
      unsigned width, unsigned height, const menu_input_pointer_t *pointer,
      int64_t now);
bool menu_media_controls_action(menu_media_controls_t *media,
      enum menu_action action, int64_t now);
/* The menu toggle in a viewer: opens the shader options of what is
 * shown, or from a page the viewer opened returns to it. False where
 * there is neither. */
bool menu_media_controls_preset_applied(menu_media_controls_t *media);
bool menu_media_controls_toggle_shaders(menu_media_controls_t *media);
void menu_media_controls_press(menu_media_controls_t *media,
      int x, int y, int64_t now);
bool menu_media_controls_release(menu_media_controls_t *media,
      unsigned x, unsigned y, int64_t now);
void menu_media_controls_free_extras(menu_media_controls_t *media);
void menu_media_controls_cancel(menu_media_controls_t *media);
void menu_media_controls_context_reset(menu_media_controls_t *media, bool preserve);
void menu_media_controls_resume(menu_media_controls_t *media,
      const gfx_media_target_t *target, int64_t now);
int menu_media_ass_draw(menu_media_controls_t *media, rsubtitle_ass_target_t *target);
void menu_media_controls_subtitle_caption(const gfx_media_subtitle_view_t *view,
      char *text, size_t size);
bool menu_media_timeline_thumb(const gfx_media_view_t *view, int progress,
      gfx_media_rect_t *thumb);
void menu_media_controls_time(char *out, size_t size, int64_t us,
      int64_t duration_us);
/* Render-thread snapshot only: no session queries or commands. */
void menu_media_controls_frame(menu_media_controls_t *media, bool retained_picture);
/* Return true when the driver supplied the icon in place of the label. */
typedef bool (*menu_media_button_t)(void *driver, gfx_display_t *display,
      void *userdata, unsigned dims, const gfx_media_rect_t *button,
      bool primary, bool paused, bool focused, bool enabled, unsigned index);
typedef void (*menu_media_timeline_t)(void *driver, gfx_display_t *display,
      void *userdata, unsigned dims, const gfx_media_view_t *view, int progress);
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
void menu_media_draw_edit(const gfx_media_view_t *view, void *ctx,
      unsigned dims, menu_grid_rect_t rect);
#endif
void menu_media_controls_draw_custom(menu_media_controls_t *media,
      gfx_display_t *display, void *userdata, unsigned dims,
      const font_data_t *font, menu_media_button_t draw_button,
      menu_media_timeline_t timeline, void *driver);
void menu_media_controls_draw(menu_media_controls_t *media,
      gfx_display_t *display, void *userdata, unsigned dims,
      const font_data_t *font);

RETRO_END_DECLS

#endif
