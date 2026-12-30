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

#ifndef __FONT_DRIVER_H__
#define __FONT_DRIVER_H__

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "../retroarch.h"

#include "video_defines.h"

RETRO_BEGIN_DECLS

/* Internal font request, never opened as a file. */
#define FONT_DRIVER_PARTICLES ":builtin:particles"
#define FONT_DRIVER_PARTICLE_FACE 1u
#define FONT_DRIVER_STROKE_BOLD_FACE 2u
#define FONT_DRIVER_STROKE_GLUI_FACE 3u
#define FONT_DRIVER_STATS ":builtin:statistics"
#define FONT_DRIVER_STATS_FACE 4u


/* Moves @atlas's samples into storage the consumer makes with @storage
 * - memory it can sample them from in place - and keeps them there as
 * the atlas grows, each buffer it moves out of handed to
 * @storage_free, the last when the font goes. False, with the atlas
 * where it was, when the storage cannot be had. */
bool font_atlas_place(struct font_atlas *atlas,
      void *(*storage)(void *user, size_t size),
      void (*storage_free)(void *user, void *buffer), void *user);

/* Adds the rectangle @pos..@end, its corners packed as dirty_xy0 and
 * dirty_xy1 are, to the @*n rectangles of @r, which holds
 * FONT_ATLAS_DIRTY_MAX: when it is full, of the rectangles and the new
 * one the two whose union adds least are joined. For a consumer that
 * keeps the regions it has staged since its last upload. */
void font_dirty_rects_add(unsigned (*r)[2], unsigned *n,
      unsigned pos, unsigned end);

/* How many rectangles @a's dirty region is sent as */
static INLINE unsigned font_atlas_dirty_rects(const struct font_atlas *a)
{
   return a->dirty_rects ? a->dirty_rects : 1;
}

/* Rectangle @i of @a's dirty region, its corners packed as dirty_xy0
 * and dirty_xy1 are */
static INLINE void font_atlas_dirty_rect(const struct font_atlas *a,
      unsigned i, unsigned *xy0, unsigned *xy1)
{
   if (a->dirty_rects)
   {
      *xy0 = a->dirty_rect[i][0];
      *xy1 = a->dirty_rect[i][1];
   }
   else
   {
      *xy0 = a->dirty_xy0;
      *xy1 = a->dirty_xy1;
   }
}

typedef struct font_renderer
{
   void *(*init)(void *data, const char *font_path,
         float font_size, bool is_threaded);
   void (*free)(void *data, bool is_threaded);
   void (*render_msg)(void *userdata,
         void *data, const char *msg, size_t msg_len,
         const struct font_params *params);
   const char *ident;

   const struct font_glyph *(*get_glyph)(void *data, uint32_t code);
   void (*bind_block)(void *data, void *block);
   void (*flush)(unsigned dims, void *data);

   int (*get_message_width)(void *data, const char *msg, size_t msg_len, float scale);
   bool (*get_line_metrics)(void* data, struct font_line_metrics **metrics);
} font_renderer_t;

/* A font rasterizer: one face, drawn one glyph at a time into a cell
 * it is handed. The glyph cache, the atlas, eviction and fallback faces
 * are font_driver.c's; a rasterizer keeps none of them and does no file
 * I/O. */
typedef struct font_rasterizer
{
   /* Opens a face on @data, the bytes of the chosen font, at @font_size
    * pixels to the em. The bytes are lent: they outlive the face and
    * are never freed by it. @owner is the reference behind them; an
    * API that keeps them past free() (CoreGraphics' data provider)
    * gets a hold of its own from font_driver_data_hold(@owner). NULL
    * @data (and @owner) means no file was found: use an internal or
    * system source if there is one (stb's built-in glyphs, the WiiU
    * shared font), or fail. */
   void *(*init)(uint8_t *data, size_t len, void *owner,
         unsigned face_index, float font_size);

   void (*free)(void *face);

   /* Nonzero when the face has a glyph for @code, 0 when it has none.
    * The value is the face's own and is passed back to render_glyph. */
   unsigned (*glyph_index)(void *face, uint32_t code);

   /* Draws glyph @gi (for codepoint @code; 0 asks for the face's
    * missing-glyph mark) into the cell at @dst, @cell_dims in
    * VIDEO_SCALE_PACK's layout, whose rows are @pitch samples apart,
    * covering the whole cell, and fills dims, draw_offset_x/y
    * and advance_x/y of @glyph, leaving its atlas offset alone.
    * On entry, zero glyph dimensions indicate an already clear cell.
    * Returns false when nothing can be drawn for @gi; nothing is then
    * drawn from the cell until another glyph is put in it. */
   bool (*render_glyph)(void *face, uint32_t code, unsigned gi,
         uint8_t *dst, unsigned pitch, unsigned cell_dims,
         enum font_atlas_format fmt, struct font_glyph *glyph);

   /* The cell every glyph of this face is drawn into, packed with
    * VIDEO_SCALE_PACK. */
   unsigned (*cell_dims)(void *face);

   void (*get_line_metrics)(void *face, struct font_line_metrics *metrics);

   /* Candidate paths for the requested font, best first, NULL
    * terminated; NULL to take the request as it stands. An empty entry
    * means the rasterizer needs no file. @face_index is written with
    * the face to use within whichever candidate is taken. */
   const char * const *(*get_default_fonts)(const char *requested,
         unsigned *face_index);

   const char *ident;

   /* Optional. Where the atlas is, before each render_glyph(): its
    * buffer, its size (VIDEO_SCALE_PACK) with rows that many samples
    * wide, and its format. A rasterizer that draws through an object
    * made over the samples (a CoreGraphics context) makes one for the
    * atlas and keeps it until the atlas moves, rather than one per
    * glyph. */
   void (*atlas_bind)(void *face, uint8_t *buffer, unsigned dims,
         enum font_atlas_format fmt);
} font_rasterizer_t;

/* A hold on the bytes lent to a rasterizer's init(), by the @owner it
 * was given, for an API that keeps them past the face's free(). NULL
 * (no @owner) declines the lend. Dropped from any thread. */
void *font_driver_data_hold(void *owner);
void font_driver_data_drop(void *hold);

/* Load the bytes of up to two menu faces during video bring-up. No
 * renderer calls are made on the worker. End after menu font creation. */
typedef struct font_preload font_preload_t;
font_preload_t *font_driver_preload_begin(const char *first, const char *second);
void font_driver_preload_end(font_preload_t *job);

/* NOTE: All functions are required to be implemented for font_renderer_driver */

typedef struct font_renderer_driver
{
   /* font_data/font_data_len carry the contents of font_path, already
    * read by font_renderer_create_default(). Renderers do no file I/O
    * of their own: a NULL font_data means no usable file was found,
    * and the renderer should fall back to whatever internal or system
    * source it has (stb's built-in glyphs, the WiiU shared font,
    * fontconfig). On success the renderer takes ownership of
    * font_data and frees it in free(). */
   /* font_data/font_data_len are the bytes of the chosen font, read by
    * font_renderer_create_default(); face_index selects the face
    * within a collection. Renderers do no file I/O and are not given a
    * path: a NULL font_data means nothing usable was found and the
    * renderer should fall back to whatever internal or system source
    * it has. A renderer only reads font_data and never frees it. */
   void *(*init)(uint8_t *font_data, size_t font_data_len,
         unsigned face_index,
         float font_size, enum font_atlas_format fmt);

   struct font_atlas *(*get_atlas)(void *data);

   /* Returns NULL if no glyph for this code is found. */
   const struct font_glyph *(*get_glyph)(void *data, uint32_t code);

   void (*free)(void *data);

   /* NULL-terminated list of candidate paths, best first. Returning
    * the list rather than a chosen path keeps path_is_valid() - and so
    * all file I/O - out of the renderers. An empty first entry means
    * "no file needed", for renderers with an internal source. */
   /* Candidate paths for the requested font, best first,
    * NULL-terminated. requested is what the caller asked for, or NULL;
    * a renderer may ignore it or resolve against it - freetype asks
    * fontconfig, which needs the request and the user's locale.
    * face_index is written with the face to use within whichever
    * candidate is taken. An empty entry means "no file needed", for a
    * renderer with an internal source. */
   const char * const *(*get_default_fonts)(const char *requested,
         unsigned *face_index);

   const char *ident;

   void (*get_line_metrics)(void* data, struct font_line_metrics **metrics);
} font_renderer_driver_t;

typedef struct font_data
{
   const font_renderer_t *renderer;
   void *renderer_data;
   float size;
   /* How this font was created, so it can be rebuilt in place when the
    * file behind it should change - switching menu language picks a
    * different TTF. Rebuilding keeps this font_data_t at the same
    * address, so every holder of the pointer stays valid. */
   struct font_data *next;          /* list of live fonts */
   void *video_data;
   char *path;                      /* NULL when the renderer chose */
   /* Set for a font whose file depends on the menu language. Kept so
    * the path can be worked out again rather than merely re-read: a
    * language change wants a different face, not the same one. */
   char *lang_pkg_dir;
   char *lang_default_path;
   bool is_threaded;
   /* A raster block is bound: text is gathered and drawn at flush */
   bool block_bound;
   bool bloom;
   /* The threading_hint font_driver_init_first() was called with, so
    * a rebuild reaches the backend on the same thread as creation. */
   bool threading_hint;
   /* The thread that made it, whose list it is on: FONT_OWNER_* */
   uint8_t owner;
   /* Retired by another thread: the link on its owner's stack */
   void *retired_next;
   /* Line metrics, read from the renderer once when the font is
    * created. Renderers fill these at init and never change them, so
    * callers can use them directly instead of asking again - which
    * some did per frame, from inside ticker animations. Scale them
    * yourself if you are drawing at other than 1.0. */
   struct font_line_metrics metrics;
} font_data_t;

/* This structure holds all objects + metadata
 * corresponding to a particular font */
typedef struct
{
   font_data_t *font;
   video_font_raster_block_t raster_block; /* ptr alignment */
   unsigned glyph_width;
   unsigned wideglyph_width;
   int line_height;
   int line_ascender;
   int line_centre_offset;
   /* The string wideglyph_width is measured from, kept so the derived
    * values above can be recomputed without the driver's help. */
   const char *wideglyph_str;
   /* font_driver generation these were computed at. When the font is
    * rebuilt underneath - switching menu language picks a different
    * face - the generation moves and they are recomputed. */
   uint32_t metrics_generation;
} font_data_impl_t;

void font_driver_bind_block(void *font_data, void *block);

/* font_path can be NULL for default font.
 *
 * @fmt is the glyph coverage precision the caller wants in the atlas.
 * Video drivers producing HDR output ask for FONT_ATLAS_FORMAT_A16;
 * everything else passes FONT_ATLAS_FORMAT_A8. Renderers without
 * 16-bit support ignore it. */

int font_renderer_create_default(
      const font_renderer_driver_t **drv,
      void **handle,
      const char *font_path, unsigned font_size,
      enum font_atlas_format fmt);

/* Renderers that upload the atlas on first draw can populate it
 * on demand instead of rasterizing every printable ASCII glyph. */
int font_renderer_create_with_preload(
      const font_renderer_driver_t **drv,
      void **handle, const char *font_path, unsigned font_size,
      enum font_atlas_format fmt, bool preload_ascii);

#if defined(HAVE_STROKE_FALLBACK) && !defined(WIIU)
void font_driver_render_stats(void *data, const char *msg, size_t len,
      const struct font_params *params);
#else
#define font_driver_render_stats(data,msg,len,params) \
   font_driver_render_msg(data,msg,len,params,NULL)
#endif

void font_driver_render_msg(void *data,
      const char *msg, size_t msg_len,
      const struct font_params *params, void *font_data);

/* Marks the start of a video frame for the glyph caches: a cell looked
 * up during a frame is not given to another codepoint before the next
 * one begins. */
void font_driver_frame_begin(void);

/* What a video driver's font draws a message with: the caller's
 * font_params, or for the on-screen message (NULL params) the message
 * position and colour from the settings, left aligned and full screen,
 * opaque, under the shadow every driver used to fill in by hand (2 px
 * down and left, at 0.3 of the colour). */
typedef struct font_params_resolved
{
   const float *color_hp;  /* The caller's float colour, or NULL */
   float x;
   float y;
   float scale;
   float x_scale;          /* Never 0 */
   float drop_mod;
   float drop_alpha;
   float color[4];         /* RGBA, 0..1, from the packed colour */
   unsigned rgba[4];       /* The same, as bytes */
   int drop_x;
   int drop_y;
   enum text_alignment text_align;
   bool full_screen;
} font_params_resolved_t;

void font_driver_resolve_params(const struct font_params *params,
      font_params_resolved_t *out);

/* The width a video driver's font gives msg at scale, through the glyph
 * cache @renderer_data that @renderer created: what a driver's
 * get_message_width returns, unless it uploads atlas cells as glyphs
 * are looked up (see gfx/font_measure.h). */
int font_renderer_get_message_width(
      const font_renderer_driver_t *renderer, void *renderer_data,
      const char *msg, size_t msg_len, float scale);

int font_driver_get_message_width(void *font_data, const char *msg, size_t len, float scale);

/* The x, from the left end of the drawn line, of a caret before byte at
 * of the one-line text line, len bytes: where it lands among the glyphs
 * as drawn, Hebrew and Arabic laid out right to left */
int font_driver_get_caret_x(void *font_data, const char *line,
      size_t len, size_t at, float scale);

#ifdef HAVE_LANGEXTRA
/* Presentation forms of the Arabic block, indexed by the low byte of
 * the codepoint: isolated, final, initial, medial; 0 where none */
extern const uint16_t font_driver_arabic_shapes[0x100][0x4];

/* The one-line msg as font_driver_render_msg() draws it, read left to
 * right, written to s, len bytes and at least FONT_LAYOUT_LINE_SIZE.
 * Returns its length, or 0 for a line with nothing right-to-left, more
 * than one line, or one too long to lay out; *rtl is set for a
 * right-to-left line. Text drawn after FONT_LRO is drawn as given, so a
 * caller that cuts this result can draw the cut piece behind that
 * mark. */
#define FONT_LAYOUT_LINE_SIZE 1536
#define FONT_LRO "\xE2\x80\xAD"
size_t font_driver_layout_line(const char *msg, size_t msg_len,
      char *s, size_t len, bool *rtl);

/* True when the len-byte character at s is a combining mark, drawn on
 * the glyph before it */
bool font_driver_is_mark(const char *s, size_t len);
#endif

/* Would rebuilding this font at this path and size produce the font
 * that is already there? Lets a caller skip a rebuild that would
 * rasterise an identical atlas and re-upload an identical texture,
 * which is most of what a layout pass asks for: the things that
 * trigger one — padding, thumbnail scale, a nav bar toggle — mostly
 * do not move any font size.
 *
 * False for a NULL handle, and for one that is no longer live or is
 * another thread's, so a context reset that cleared or released its
 * fonts always rebuilds.
 * Conservative in both directions: it answers no whenever it cannot
 * be sure, and a wrong no only costs the work that would have been
 * done anyway. Callers must pass the same size they would pass to the
 * font builder, after any clamping of their own. */
bool font_driver_matches(const font_data_t *font,
      const char *path, float size);

void font_driver_free(font_data_t *font);

/* Release a font whose replacement has already been built, once the
 * frames that could still be reading its atlas have gone out.
 *
 * For callers that rebuild a font from a render path, which runs
 * before the video driver's frame function in the same iteration: a
 * plain font_driver_free() there can release an atlas a command list
 * still references, which drivers with deferred submission do not
 * survive. Build the replacement first, retire the old handle with
 * this, and keep drawing.
 *
 * Any thread may retire a font; one made on another thread is handed
 * to that thread, which frees it on its own frames.
 *
 * The handle must not be used again after this call. */
void font_driver_free_deferred(font_data_t *font);

/* Age the calling thread's deferred queue by one frame, releasing
 * whatever has come due. Called once per frame after the frame has
 * been handed to the driver: from video_driver_frame() on the main
 * thread, and by the threaded wrapper on the video thread. With flush
 * set, everything is released immediately, for teardown paths where
 * there is no later frame to wait for. */
void font_driver_free_pending(bool flush);

/* The menu language has changed: the fonts that follow it are rebuilt
 * in place, the calling thread's now and the threaded video thread's
 * at its next frame (font_driver_follow_language()), without tearing
 * down the video driver. Fonts whose path is unchanged are left alone.
 * Returns the number of the calling thread's fonts rebuilt. */
unsigned font_driver_reload_fonts(void);

/* The calling thread's fonts that follow the language, rebuilt if it
 * has changed since they last were. Returns the number rebuilt. */
unsigned font_driver_follow_language(void);

/* Rebuild the shared OSD font in place against a path and a size. An
 * empty or NULL font_path means "let the renderer choose", as at
 * creation.
 *
 * Returns false only where there is no shared OSD font to rebuild:
 * video is not up, or the driver keeps its font privately (sdl, sdl2,
 * xvideo, vg, omap, oga, exynos) and needs a driver reinit to pick
 * the change up. That is for the caller to handle, not an error.
 *
 * A rebuild that fails returns true and keeps the working font: the
 * setting does not take, but the text survives. */
bool font_driver_reinit_osd(const char *font_path, float font_size);

/* The font file the current menu language needs, relative to the
 * assets pkg directory, or NULL when it has no special requirement
 * and the caller's own default should be used.
 *
 * One copy of this decision. It was four - ozone, materialui,
 * gfx_widgets and file_path_special each carried the same switch -
 * which is three places to forget when a language is added. */
const char *font_driver_language_font_file(void);

/* Declare that this font's file follows the menu language, and give
 * the two things needed to work it out again: the assets pkg
 * directory the language fonts live in, and the path to use when the
 * language needs no special font. font_driver_reload_fonts() then
 * re-resolves instead of re-reading. */
void font_driver_set_language_font(font_data_t *font,
      const char *pkg_dir, const char *default_path);

/* Returns a monotonic counter incremented on every font free;
 * see font_driver.c for rationale. Used to validate externally
 * cached per-font derived data */
uint32_t font_driver_get_generation(void);

/* Recompute the derived metrics above if the font has been rebuilt
 * since they were last worked out. Cheap when nothing has changed:
 * one integer compare. */
void font_driver_sync_impl(font_data_impl_t *font_data);

void font_flush(
      unsigned video_dims,
      font_data_impl_t *font_data);

/* Main thread, at video init before the wrapper spawns; see the
 * capture in font_driver.c. */
void font_driver_bind_video_state(void *video_st);

font_data_t *font_driver_init_first(
      void *video_data,
      const char *font_path,
      float font_size,
      bool threading_hint,
      bool is_threaded,
      const font_renderer_t *backend);

/* A padded, soft coverage mask with the original metrics. NULL on backends
 * without the shared glyph cache; callers keep their crisp font as fallback. */
font_data_t *font_driver_init_first_bloom(void *video_data,
      const char *font_path, float font_size, bool threading_hint,
      bool is_threaded, const font_renderer_t *backend);

void font_driver_init_osd(
      void *video_data,
      const video_info_t *video_info,
      bool is_threaded,
      const font_renderer_t *backend);

/* Frees the OSD font only if it was built against @video_data. Use
 * this from any teardown that may run out of order with respect to the
 * next init. */
void font_driver_free_osd_for(void *video_data);

extern const font_rasterizer_t stb_font_rasterizer;
extern const font_rasterizer_t freetype_font_rasterizer;
extern const font_rasterizer_t coretext_font_rasterizer;

RETRO_END_DECLS

#endif
