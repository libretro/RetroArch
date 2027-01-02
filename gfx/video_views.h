/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#ifndef __VIDEO_VIEWS_H
#define __VIDEO_VIEWS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>
#include <retro_atomic.h>
#include <rthreads/retro_seqlatch.h>
#include <retro_common_api.h>
#include <libretro.h>

RETRO_BEGIN_DECLS

enum video_stereo_mode
{
   VIDEO_STEREO_MODE_2D = 0,
   VIDEO_STEREO_MODE_SBS_HALF,
   VIDEO_STEREO_MODE_SBS_FULL,
   VIDEO_STEREO_MODE_TOP_BOTTOM,
   VIDEO_STEREO_MODE_ANAGLYPH,
   VIDEO_STEREO_MODE_INTERLACED,
   VIDEO_STEREO_MODE_LAST
};

enum video_screen_layout
{
   VIDEO_SCREEN_LAYOUT_VERTICAL = 0,
   VIDEO_SCREEN_LAYOUT_HORIZONTAL,
   VIDEO_SCREEN_LAYOUT_AUTO,
   VIDEO_SCREEN_LAYOUT_LARGE_SMALL,
   VIDEO_SCREEN_LAYOUT_HYBRID,
   VIDEO_SCREEN_LAYOUT_SINGLE,
   VIDEO_SCREEN_LAYOUT_LAST
};

/* Where Large + Small and Hybrid put the small screens */
enum video_small_position
{
   VIDEO_SMALL_POSITION_RIGHT_TOP = 0,
   VIDEO_SMALL_POSITION_RIGHT,          /* the default */
   VIDEO_SMALL_POSITION_RIGHT_BOTTOM,
   VIDEO_SMALL_POSITION_LEFT_TOP,
   VIDEO_SMALL_POSITION_LEFT,
   VIDEO_SMALL_POSITION_LEFT_BOTTOM,
   VIDEO_SMALL_POSITION_ABOVE,
   VIDEO_SMALL_POSITION_BELOW,
   VIDEO_SMALL_POSITION_LAST
};

typedef struct video_layout_values
{
   float ratio;
   unsigned layout;           /* VIDEO_SCREEN_LAYOUT_ */
   unsigned gap;              /* core pixels */
   unsigned small_position;   /* VIDEO_SMALL_POSITION_ */
   unsigned small_size;       /* percent */
   unsigned rotation;         /* quarter turns CCW, 0-3 */
   bool swap;
} video_layout_values_t;

/* The widest gap between screens, in core pixels */
#define VIDEO_SCREEN_GAP_MAX 256

/* video_split_screens: a frame from a core that gives no view map, cut
 * into two screens of its own (video_views_split()) */
enum video_split_screens
{
   VIDEO_SPLIT_SCREENS_OFF = 0,
   VIDEO_SPLIT_SCREENS_STACKED,
   VIDEO_SPLIT_SCREENS_SIDE_BY_SIDE,
   VIDEO_SPLIT_SCREENS_LAST
};

/* video_split_gap's most frame pixels between the two screens */
#define VIDEO_SPLIT_GAP_MAX 256

/* Headset input settings (video_openxr_controllers, video_openxr_laser,
 * video_openxr_laser_beam, video_openxr_touch_hands,
 * video_openxr_touch_button). */
enum video_openxr_controllers
{
   VIDEO_OPENXR_CONTROLLERS_COMBINED = 0,
   VIDEO_OPENXR_CONTROLLERS_SEPARATE,
   VIDEO_OPENXR_CONTROLLERS_LAST
};

enum video_openxr_laser
{
   VIDEO_OPENXR_LASER_AUTO = 0,
   VIDEO_OPENXR_LASER_ALWAYS,
   VIDEO_OPENXR_LASER_OFF,
   VIDEO_OPENXR_LASER_LAST
};

enum video_openxr_touch_hands
{
   VIDEO_OPENXR_TOUCH_HANDS_BOTH = 0,
   VIDEO_OPENXR_TOUCH_HANDS_LEFT,
   VIDEO_OPENXR_TOUCH_HANDS_RIGHT,
   VIDEO_OPENXR_TOUCH_HANDS_NONE,
   VIDEO_OPENXR_TOUCH_HANDS_LAST
};

enum video_openxr_touch_button
{
   VIDEO_OPENXR_TOUCH_BUTTON_TRIGGER = 0,
   VIDEO_OPENXR_TOUCH_BUTTON_GRIP,
   VIDEO_OPENXR_TOUCH_BUTTON_STICK,
   VIDEO_OPENXR_TOUCH_BUTTON_BUMPER,
   VIDEO_OPENXR_TOUCH_BUTTON_A,
   VIDEO_OPENXR_TOUCH_BUTTON_B,
   VIDEO_OPENXR_TOUCH_BUTTON_X,
   VIDEO_OPENXR_TOUCH_BUTTON_Y,
   VIDEO_OPENXR_TOUCH_BUTTON_LAST
};

/* What a core is told the headset shows, cycled by the Headset View
 * hotkey and never saved: IMMERSIVE reports what the headset can do,
 * STEREOSCOPIC withholds RETRO_VIDEO_VIEWS_STATUS_HMD, FLAT also
 * RETRO_VIDEO_VIEWS_STATUS_STEREO. */
enum video_headset_view
{
   VIDEO_HEADSET_VIEW_IMMERSIVE = 0,
   VIDEO_HEADSET_VIEW_STEREOSCOPIC,
   VIDEO_HEADSET_VIEW_FLAT,
   VIDEO_HEADSET_VIEW_LAST
};

enum video_openxr_laser_beam
{
   VIDEO_OPENXR_LASER_BEAM_OFF = 0,
   VIDEO_OPENXR_LASER_BEAM_EDIT,
   VIDEO_OPENXR_LASER_BEAM_ALWAYS,
   VIDEO_OPENXR_LASER_BEAM_LAST
};

/* Snap to Angles: the step edit mode turns and tilts a held item in
 * (video_openxr_edit_snap_angles). */
enum video_openxr_edit_snap_angles
{
   VIDEO_OPENXR_EDIT_SNAP_ANGLES_OFF = 0,
   VIDEO_OPENXR_EDIT_SNAP_ANGLES_15,
   VIDEO_OPENXR_EDIT_SNAP_ANGLES_30,
   VIDEO_OPENXR_EDIT_SNAP_ANGLES_45,
   VIDEO_OPENXR_EDIT_SNAP_ANGLES_90,
   VIDEO_OPENXR_EDIT_SNAP_ANGLES_LAST
};

/* Hinge Gap: the gap edit mode leaves between screens whose edges
 * meet (video_openxr_edit_hinge_gap). */
enum video_openxr_edit_hinge_gap
{
   VIDEO_OPENXR_EDIT_HINGE_GAP_0 = 0,
   VIDEO_OPENXR_EDIT_HINGE_GAP_1,
   VIDEO_OPENXR_EDIT_HINGE_GAP_2,
   VIDEO_OPENXR_EDIT_HINGE_GAP_3,
   VIDEO_OPENXR_EDIT_HINGE_GAP_5,
   VIDEO_OPENXR_EDIT_HINGE_GAP_10,
   VIDEO_OPENXR_EDIT_HINGE_GAP_LAST
};

/* Edit Smoothing: how much edit mode steadies the controllers' aim
 * (video_openxr_edit_smoothing). */
enum video_openxr_edit_smoothing
{
   VIDEO_OPENXR_EDIT_SMOOTHING_OFF = 0,
   VIDEO_OPENXR_EDIT_SMOOTHING_LOW,
   VIDEO_OPENXR_EDIT_SMOOTHING_MEDIUM,
   VIDEO_OPENXR_EDIT_SMOOTHING_HIGH,
   VIDEO_OPENXR_EDIT_SMOOTHING_LAST
};

/* video_openxr_placement: where the headset keeps the screens. */
enum video_openxr_placement
{
   VIDEO_OPENXR_PLACEMENT_FIXED = 0,
   VIDEO_OPENXR_PLACEMENT_FOLLOW,
   VIDEO_OPENXR_PLACEMENT_LAZY,
   VIDEO_OPENXR_PLACEMENT_LAST
};

/* video_openxr_refresh_rate: one of these, or a rate in Hz. */
enum video_openxr_refresh
{
   VIDEO_OPENXR_REFRESH_AUTO = 0,
   VIDEO_OPENXR_REFRESH_HEADSET
};

/* The most refresh rates read from a headset's list. */
#define VIDEO_HEADSET_MAX_RATES 16

/* An origin in VIDEO_POS_PACK's layout and a size in
 * VIDEO_SCALE_PACK's, as video_viewport_t keeps them. */
typedef struct video_views_rect
{
   unsigned pos;
   unsigned dims;
} video_views_rect_t;

struct video_shader;
struct video_screen_shaders_report;

#define VIDEO_VIEWS_CAP_BLENDS (RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA \
      | RETRO_VIDEO_VIEWS_STATUS_BLEND_ADD \
      | RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY \
      | RETRO_VIDEO_VIEWS_STATUS_BLEND_NONE)
#define VIDEO_VIEWS_CAP_ROTATION (1u << 30)
#define VIDEO_VIEWS_CAP_UPRIGHT (1u << 31)

typedef struct video_views_layer
{
   float x, y, width, height;  /* root-relative; a zero side is unresolved */
   float opacity;             /* full precision; 1 is solid */
   uint8_t root;
   uint8_t blend;
} video_views_layer_t;

typedef struct video_views_stack
{
   unsigned caps;
   unsigned bounds;   /* eligible layers, including ABSENT */
   unsigned argb;     /* ARGB8888 image layers, set by validation */
   video_views_layer_t layers[RETRO_VIDEO_VIEWS_MAX];
   uint8_t order[RETRO_VIDEO_VIEWS_MAX];  /* bounds, in drawing order */
   uint8_t count;
} video_views_stack_t;

/* A validated copy of a core's view map. */
typedef struct video_views_map
{
   struct retro_video_view views[RETRO_VIDEO_VIEWS_MAX];
   unsigned num_views;
   unsigned num_screens;
   /* A session's merged map only: the console each view belongs to. */
   unsigned num_units;
   uint8_t unit[RETRO_VIDEO_VIEWS_MAX];
   /* Bit s is screen s. */
   unsigned no_input;   /* RETRO_VIDEO_SCREEN_FLAG_NO_INPUT */
   unsigned viewless;   /* below num_screens with no view */
   /* The frontend's, set per frame; validation leaves them 0. */
   unsigned left_out;   /* ABSENT, or its Display resolved to Off: no place */
   unsigned blank;      /* BLANK and not left out: a place, drawn black */
   /* The frontend's arrangement, set with the masks; validation leaves
    * it 0. */
   unsigned over;       /* screens drawn as insets this frame */
   uint32_t base;       /* 4 bits a screen: an inset's base, a sized screen's */
   uint32_t anchor;     /* 4 bits a screen: an inset's anchor, 1-8 */
   uint8_t opacity[RETRO_VIDEO_VIEWS_MAX];  /* an inset's; 255 solid */
   float size[RETRO_VIDEO_VIEWS_MAX];       /* of its base's height; 0 none */
   /* Set by validation. */
   unsigned image;                              /* screens drawn from an image */
   unsigned image_dims[RETRO_VIDEO_VIEWS_MAX];  /* VIDEO_SCALE_PACK */
   float image_aspect[RETRO_VIDEO_VIEWS_MAX];   /* display w / h */
   /* Map validation and unavailable submitted pixels. Output
    * capability is resolved separately on each arrangement. */
   unsigned rules_out;
   /* Set by validation. */
   unsigned layer;       /* show LAYER */
   unsigned upright;     /* UPRIGHT where SET_ROTATION would turn it */
   video_views_stack_t stack;
   /* The frontend's, set per frame; validation leaves them 0. */
   uintptr_t image_tex[RETRO_VIDEO_VIEWS_MAX];  /* 0 until a picture landed */
   uint8_t image_gen[RETRO_VIDEO_VIEWS_MAX];    /* moves when one lands */
   unsigned image_argb;                         /* textures with straight alpha */
   unsigned nearest;                            /* screens sampled nearest */
   /* The frontend's, set by arrange. */
   unsigned integer;       /* resolved Integer Scale On, INTEGER included */
   unsigned integer_core;  /* integer's value came from the core's INTEGER */
   /* The frontend's, set by video_views_places(); validation leaves
    * them 0. */
   uint32_t place;         /* 4 bits a screen: its rank from 1; all 0: by number */
   uint32_t swap;          /* 4 bits a screen: 1 + the one it trades with; 0 none */
   unsigned emphasis;      /* screens to put first where one is larger */
   /* The frontend's, set per frame; validation leaves it 0. */
   unsigned unshaded;      /* drawn without a shader: None, or a file that cannot run */
   /* The frontend's, set per frame by video_screen_shaders_frame();
    * validation leaves them 0. own_preset and own_gen are by slot: a
    * screen's slot is VIDEO_VIEWS_NIBBLE(own_slot, s). An own_gen with
    * a NULL own_preset is a retired generation to release, never to
    * build. */
   unsigned own;           /* a file of its own, running */
   uint32_t own_slot;      /* 4 bits a screen: its file's slot */
   const struct video_shader *own_preset[RETRO_VIDEO_SCREENS_MAX]; /* lent; NULL unused */
   int own_gen[RETRO_VIDEO_SCREENS_MAX];
   struct video_screen_shaders_report *own_report;
} video_views_map_t;

#define VIDEO_VIEWS_NIBBLE(bits, s) (((bits) >> ((s) * 4)) & 0xfu)

typedef struct video_views_frect
{
   double x;
   double y;
   double w;
   double h;
} video_views_frect_t;

#define VIDEO_VIEWS_NAME_SIZE 32   /* bytes kept of a screen's name, with its NUL */
#define VIDEO_VIEWS_IMAGE_MAX 4096 /* largest picture side taken */
#define VIDEO_VIEWS_LAYER_EXTENT 64.0f   /* a LAYER's rectangle bound */

/* One validated retro_video_screen. */
typedef struct video_views_screen
{
   unsigned flags;
   unsigned state;
   unsigned show;
   unsigned base;
   unsigned anchor;
   unsigned order;
   unsigned owners;
   unsigned swap_with;
   unsigned group;
   float size;
   float opacity;
   unsigned blend;
   unsigned z;
   float x;
   float y;
   float width;
   float height;
   char name[VIDEO_VIEWS_NAME_SIZE];   /* "" when the core gave none */
} video_views_screen_t;

typedef struct video_views_screens
{
   video_views_screen_t screens[RETRO_VIDEO_SCREENS_MAX];
   unsigned count;                     /* 0: the map describes no screens */
} video_views_screens_t;

/* Screen names crossing from the main thread, their one writer, to any
 * thread (rthreads/retro_seqlatch.h). Zeroed: every name "", stamp 0. */
typedef struct video_views_names
{
   char name[RETRO_VIDEO_SCREENS_MAX][VIDEO_VIEWS_NAME_SIZE];
} video_views_names_t;

#define VIDEO_VIEWS_NAMES_WORDS \
   RETRO_SEQLATCH_WORDS(sizeof(video_views_names_t))

typedef struct video_views_names_box
{
   retro_atomic_int_t seq;
   retro_atomic_int_t words[2 * VIDEO_VIEWS_NAMES_WORDS];
} video_views_names_box_t;

void video_views_names_publish(video_views_names_box_t *box,
      const video_views_names_t *names);

/* Returns the stamp it read at. */
int video_views_names_read(video_views_names_box_t *box,
      video_views_names_t *out);

typedef struct video_screen_xr
{
   float x;
   float y;
   float z;
   float yaw;
   float pitch;
   float roll;
   float scale;
   bool visible;
} video_screen_xr_t;

void video_views_xr_reset(video_screen_xr_t *screens, unsigned count);
void video_views_xr_normalize(video_screen_xr_t *screen);

bool video_views_validate(const struct retro_video_view *views,
      unsigned num_views, video_views_map_t *out);

/* A whole SET_VIDEO_VIEWS argument: its views, and its screens when it
 * sets RETRO_VIDEO_VIEWS_FLAG_SCREENS. Writes @out and @screens only
 * when it returns true. */
bool video_views_validate_map(const struct retro_video_views *in,
      video_views_map_t *out, video_views_screens_t *screens);

/* Resolve layers after inset anchors are assigned. Extend left_out with
 * layers and their dependent insets that cannot draw. */
void video_views_stack_resolve(video_views_map_t *map,
      const video_views_screens_t *screens, unsigned caps);

/* Remove unsupported members from a copy of an arranged map. */
void video_views_stack_restrict(video_views_map_t *map,
      unsigned caps, bool turned);

bool video_views_fit_frame(const video_views_map_t *map,
      unsigned frame_dims);

/* Rescale every rectangle for a CPU filter's output size. Widths scale
 * alone so the two eyes of a screen stay the same size. A view keeps
 * its display aspect ratio. */
void video_views_scale(video_views_map_t *map,
      unsigned in_dims, unsigned out_dims);

/* A view's display aspect ratio: its own, or width / height. */
double video_views_aspect(const struct retro_video_view *v);

/* Screen @screen's display size in source units: its EYE_NONE (or
 * left) view's height times its aspect; on an odd @rotation, the view's
 * width tall at the inverse aspect. A screen that is not an inset and
 * has a size is size times its base's extent tall, at its own (turned)
 * aspect. An image screen's own height is its picture's; its aspect is
 * never turned. False with nothing to draw. */
bool video_views_extent(const video_views_map_t *map, unsigned screen,
      unsigned rotation, double *w, double *h);

typedef struct video_views_extent
{
   float x, y, width, height;
} video_views_extent_t;

/* Bounds in the root's displayed units, including eligible ABSENT
 * members. Aspect is pre-turn; core_rotation is in quarter turns. */
bool video_views_stack_bounds(const video_views_map_t *map, unsigned root,
      float aspect, unsigned core_rotation, video_views_extent_t *out);

/* A view or an image: @screen has something to draw, left out or not. */
bool video_views_has_place(const video_views_map_t *map, unsigned screen);

/* An inset's rectangle in @base's units: at @anchor inside @base,
 * @size of its height tall at @aspect (w / h), shrunk to fit inside
 * @base with the aspect kept. */
void video_views_inset(const video_views_frect_t *base, unsigned anchor,
      double size, double aspect, video_views_frect_t *out);

/* Index of the view showing @screen to @eye: its EYE_NONE view if it has
 * one, else the matching eye, and for EYE_NONE the left. -1 if none. */
int video_views_find(const video_views_map_t *map,
      unsigned screen, unsigned eye);

/* A tracked map's eyes: true when the map holds exactly one LEFT and
 * one RIGHT view, neither on a screen left out, their indices in
 * eyes[0] and eyes[1]; else -1. */
bool video_views_eye_pair(const video_views_map_t *map, int eyes[2]);

/* The views of @roots and their insets as a map of their own in @out,
 * their screens counted from 0 in @map's order, bases renumbered with
 * them; @index[i] is @out's view i's index in @map. A screen without
 * its swap partner takes that partner's place; one emphasis bit
 * survives, the large screen's. For a driver that shows some screens on
 * one display and the rest on another. False, with @out emptied, when
 * none of those screens has a place. */
bool video_views_select_screens(const video_views_map_t *map,
      unsigned roots, video_views_map_t *out, unsigned *index);

/* The map a frame of @frame_dims is cut into by @mode, a
 * video_split_screens: two screens, top and bottom or left and right,
 * of the same size, with @gap frame pixels between them that neither
 * shows. @pixel_aspect is the frame's pixel aspect ratio, 0 or less for
 * square pixels. False, with @out emptied, when @mode is Off or the
 * frame leaves no pixel to a screen. */
bool video_views_split(unsigned mode, unsigned gap, unsigned frame_dims,
      float pixel_aspect, video_views_map_t *out);

/* The map for one frame: a copy scaled from the core's frame size to the
 * size the driver receives. False, with out emptied, when there is no map
 * or it does not fit the frame. */
bool video_views_snapshot(const video_views_map_t *map,
      unsigned frame_dims, unsigned out_dims,
      video_views_map_t *out);

/* Hybrid shows a root twice, its insets with it, in each eye */
#define VIDEO_VIEWS_MAX_SHOWN      (RETRO_VIDEO_VIEWS_MAX * 2)
#define VIDEO_VIEWS_MAX_PLACEMENTS (VIDEO_VIEWS_MAX_SHOWN * 2)

#define VIDEO_VIEWS_PLACEMENT_BLANK (1u << 0)   /* drawn black */
#define VIDEO_VIEWS_PLACEMENT_INSET (1u << 1)   /* drawn over its base's */
#define VIDEO_VIEWS_PLACEMENT_IMAGE (1u << 2)   /* view holds the screen */
#define VIDEO_VIEWS_PLACEMENT_LAYER (1u << 3)
#define VIDEO_VIEWS_PLACEMENT_BLEND_BITS(b) ((b) << 4)
#define VIDEO_VIEWS_PLACEMENT_BLEND(flags)  (((flags) >> 4) & 3u)
#define VIDEO_VIEWS_PLACEMENT_TURN_BITS(t) (((t) & 3u) << 6)
#define VIDEO_VIEWS_PLACEMENT_TURN(flags)  (((flags) >> 6) & 3u)
/* Bits 8-15 hold 255 minus the opacity, so flags 0 is solid. */
#define VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(a) ((255u - (a)) << 8)
#define VIDEO_VIEWS_PLACEMENT_ALPHA(flags)  (255u - (((flags) >> 8) & 0xffu))
#define VIDEO_VIEWS_PLACEMENT_CUT (1u << 16)
#define VIDEO_VIEWS_PLACEMENT_STACK_ROOT (1u << 17)

/* One view drawn into one eye's area. */
typedef struct video_views_placement
{
   video_views_rect_t dst;   /* canvas pixels, top-left origin */
   unsigned view;            /* the map's view, or an IMAGE's screen */
   unsigned area;            /* 0: left eye or the only area, 1: right eye */
   unsigned flags;           /* VIDEO_VIEWS_PLACEMENT_* */
   /* Fraction of the turned source, used only with PLACEMENT_CUT. */
   video_views_extent_t src;
} video_views_placement_t;

typedef struct video_views_layout
{
   video_views_rect_t areas[2];
   unsigned num_placements;
   unsigned num_areas;
   /* What the placements are drawn into: the window, or for anaglyph and
    * interlaced an offscreen image holding both eyes side by side, which
    * a final pass blends into the window. */
   unsigned canvas_dims;
   /* The size the menu and widgets lay out at. */
   unsigned ui_dims;
   /* The params' stereo mode, so drivers pick the blend without reading
    * settings. */
   unsigned stereo_mode;
   bool offscreen;
   /* The UI is drawn once and placed in each eye's area. */
   bool ui_per_eye;
   uint8_t turn;
   bool has_stacks;
   /* Last: a copy takes only those in use, and what follows them is
    * not defined */
   video_views_placement_t placements[VIDEO_VIEWS_MAX_PLACEMENTS];
} video_views_layout_t;

/* The bytes of a layout with @count placements in use */
#define VIDEO_VIEWS_LAYOUT_BYTES(count) \
   (offsetof(video_views_layout_t, placements) \
    + (count) * sizeof(video_views_placement_t))

static INLINE void video_views_layout_copy(video_views_layout_t *out,
      const video_views_layout_t *in)
{
   memcpy(out, in, VIDEO_VIEWS_LAYOUT_BYTES(in->num_placements));
}

static INLINE void video_views_layout_clear(video_views_layout_t *out)
{
   memset(out, 0, VIDEO_VIEWS_LAYOUT_BYTES(0));
}

/* What the settings give every layout, filled once a frame on the main
 * thread */
typedef struct video_views_layout_settings
{
   video_views_rect_t custom_vp;   /* window pixels; dims 0: none */
   float single_aspect;
   float ratio;                    /* this to small_size: as in the params */
   unsigned gap;
   unsigned small_position;
   unsigned small_size;
   unsigned stereo_mode;
   unsigned screen_layout;
   unsigned rotation;
   unsigned core_rotation;    /* rotation minus this is the user's turn */
   unsigned layout_rotation;  /* whole layout turn CCW, 0-3 */
   bool stretch;
   bool swap_eyes;
   bool swap_screens;    /* the map has the pairs; XVideo compares this */
   bool scale_integer;   /* global; the map's integer bits decide */
} video_views_layout_settings_t;

typedef struct video_views_layout_params
{
   const video_views_map_t *map;
   /* One root only, insets aside. custom_vp is the custom viewport in
    * window pixels, or NULL; single_aspect is the aspect ratio setting's
    * value, or 0 for the view's own; stretch fills the area instead. */
   const video_views_rect_t *custom_vp;
   float single_aspect;
   /* Large + Small and Hybrid: the large screen's scale is this many
    * times the others', which sit at small_position; below 1 is 1 */
   float ratio;
   unsigned gap;              /* core pixels between neighbours */
   unsigned small_position;   /* enum video_small_position */
   /* Vertical and Horizontal: percent of the shared scale for the
    * screens after the first; 0 is 100 */
   unsigned small_size;
   bool stretch;
   unsigned dims;
   unsigned stereo_mode;
   unsigned screen_layout;
   unsigned exclude_screens;
   unsigned rotation;
   unsigned core_rotation;
   unsigned layout_rotation;  /* whole layout turn CCW, 0-3 */
   bool swap_eyes;
   /* The global Integer Scale, read only for a root sharing its area
    * whose On came from the core's INTEGER; the map's bits decide */
   bool scale_integer;
} video_views_layout_params_t;

void video_views_layout(const video_views_layout_params_t *params,
      video_views_layout_t *out);

/* A session frame packs its consoles' cells in the grid that shows them
 * biggest in this area, the gap apart. */
#define VIDEO_VIEWS_SESSION_GAP 2
#define VIDEO_VIEWS_SESSION_AREA VIDEO_SCALE_PACK(1920, 1080)

/* The frame @units cells of @cell_dims pack into, and each cell's
 * origin, VIDEO_POS_PACK'd, in @origins. */
void video_views_session_cells(unsigned units, unsigned cell_dims,
      unsigned *frame_dims, unsigned *origins);

/* The maps of @units consoles as one, in console order: each view moved
 * to its cell, screens counted on and unit[] set. A console without a
 * map shows its whole frame at its entry in @aspects (NULL or 0: the
 * view's own). False, with @out emptied, past RETRO_VIDEO_VIEWS_MAX
 * views or screens. */
bool video_views_merge(video_views_map_t *out,
      const video_views_map_t *maps, const unsigned *frame_dims,
      const float *aspects, const unsigned *origins, unsigned units);

/* A point normalised to the frame as pointers read it, moved into
 * @unit's own frame (@origin, @unit_dims) when it lies in one of that
 * console's views; false, leaving it, otherwise. */
bool video_views_unit_point(const video_views_map_t *map, unsigned unit,
      unsigned origin, unsigned unit_dims, unsigned frame_dims,
      int16_t *x, int16_t *y);

/* The screen @p draws, an image's or a view's. */
unsigned video_views_placement_screen(const video_views_map_t *map,
      const video_views_placement_t *p);

/* Whether @a and @b draw the same views in the same places with the
 * same flags. */
bool video_views_layout_same(const video_views_layout_t *a,
      const video_views_layout_t *b);

/* Screens below num_screens with a place of their own: not viewless,
 * left out or an inset. */
unsigned video_views_roots(const video_views_map_t *map);

/* @roots and the insets over them. */
unsigned video_views_with_insets(const video_views_map_t *map,
      unsigned roots);

/* @roots, their insets and their visible stack layers, without
 * separately routing layers. */
unsigned video_views_stack_members(const video_views_map_t *map,
      unsigned roots);

/* The places of @map's screens from the core's @screens (NULL: by
 * number), and with @swap the pairs that trade them: in Hybrid and
 * Single one of them has the large screen. @emphasis: the emphasised
 * screens to honour. A session's map gets none. */
void video_views_places(video_views_map_t *map,
      const video_views_screens_t *screens, unsigned screen_layout,
      bool swap, unsigned emphasis);

#define VIDEO_VIEWS_EMPHASIS_HOLD 30   /* frames */

typedef struct video_views_emphasis
{
   unsigned held;
   unsigned want;
   unsigned frames;
   bool valid;
} video_views_emphasis_t;

/* The emphasis to use this frame: the first seen at once, a later one
 * after it was wanted for EMPHASIS_HOLD frames in a row. */
unsigned video_views_emphasis_take(video_views_emphasis_t *e,
      unsigned want);

/* The layout Next Layout goes to from @now: the next VIDEO_SCREEN_LAYOUT_
 * whose bit is in @ticked, round again; @now when no other one's is. */
unsigned video_views_next_layout(unsigned now, unsigned ticked);

/* The screens shown where @screens would be without the swap. */
unsigned video_views_swapped(const video_views_map_t *map,
      unsigned screens);

/* The size the menu and widgets lay out at: one eye's UI size when
 * @layout draws the UI per eye, else @dims. NULL is a frame drawn
 * whole. */
unsigned video_views_ui_dims(const video_views_layout_t *layout,
      unsigned dims);

/* The part of @r inside a target of size @dims, in @out; false when
 * nothing is. */
bool video_views_clip(const video_views_rect_t *r,
      unsigned dims, video_views_rect_t *out);

/* The part of placement @p drawn into a target of size @dims, in @out:
 * what is inside its area and the target. False when nothing is. A
 * custom viewport can be larger than the window, and under threaded
 * video a frame can carry placements made for the window's previous
 * size. */
bool video_views_visible(const video_views_layout_t *layout,
      const video_views_placement_t *p, unsigned dims,
      video_views_rect_t *out);

/* The part of view @v that @cut shows, @cut being part of the rectangle
 * @dst the whole view is scaled to: for a blitter that scales a source
 * rectangle into a destination one, as video_views_visible cut it. At
 * least one pixel each way. */
void video_views_cut_source(const struct retro_video_view *v,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      video_views_rect_t *out);

/* The rectangle of @view's first placement drawn into a target of
 * size @dims, which its shader passes are sized for; all_areas false
 * draws the first area only. False when no placement of the view
 * shows, a blank one showing nothing of it. */
bool video_views_first_drawn(const video_views_layout_t *layout,
      unsigned view, bool all_areas, unsigned dims,
      video_views_rect_t *out);

/* Window point to packed-frame pointer coordinates, through @layout,
 * VIDEO_POS_PACK'd into @res_pos. @map and @frame_dims are the core's
 * own. A point on any copy of a screen lands in that screen's EYE_NONE
 * or left-eye rectangle. NO_INPUT screens and images are not there:
 * with only those placed, every point is off every view. */
bool video_views_map_point(const video_views_layout_t *layout,
      const video_views_map_t *map, unsigned frame_dims,
      int x, int y, bool report_oob, uint32_t *res_pos);

/* A packed-frame point, in frame pixels, that lies in a view of a
 * NO_INPUT screen and in no view of a screen that takes input. */
bool video_views_point_no_input(const video_views_map_t *map, int x, int y);

/* Window point to the coordinates the menu and widgets lay out in,
 * through @layout. A per-eye UI: through the area the point is in, or
 * the nearer one, so a point outside both stays outside the UI. NULL,
 * or a UI drawn once, leaves the point as it is. */
void video_views_ui_point(const video_views_layout_t *layout,
      int x, int y, int *res_x, int *res_y);

/* Where touches on a display of a console's own land in the core's
 * packed frame: the views it shows, written by the video driver and read
 * by the input driver without a lock, behind a sequence count that is
 * odd while they change. Zeroed, it holds none. */
typedef struct video_views_touch
{
   video_views_rect_t dst[VIDEO_VIEWS_MAX_SHOWN];
   struct retro_video_view src[VIDEO_VIEWS_MAX_SHOWN];
   unsigned count;
   unsigned no_input;   /* bit i: entry i takes no input */
   unsigned dims;
   unsigned frame_dims;
   unsigned turn;       /* whole layout turn CCW, 0-3 */
   retro_atomic_int_t seq;
} video_views_touch_t;

/* @layout's placements, of @map's views through @index (the selection's
 * to the map's), on a display of size @dims; @frame_dims the packed
 * frame's. Images take no entry. A NULL @layout holds none. */
void video_views_touch_publish(video_views_touch_t *t,
      const video_views_map_t *map, const video_views_layout_t *layout,
      const unsigned *index, unsigned dims, unsigned frame_dims);

/* A touch, -0x7fff to 0x7fff across the display, to the core's pointer
 * in its packed frame, -0x8000 off the views that take input. False,
 * with @res_x and @res_y as they were, when the display shows no views. */
bool video_views_touch_point(video_views_touch_t *t, int x, int y,
      int16_t *res_x, int16_t *res_y);

/* A canvas's two halves, each of size @dims, into @out for the CPU
 * drivers, XRGB8888 with strides in pixels: anaglyph by Dubois'
 * least-squares red/cyan matrices, or interlaced, even rows from the
 * left half and odd from the right. */
void video_views_blend_xrgb8888(const uint32_t *canvas,
      size_t canvas_stride, uint32_t *out, size_t out_stride,
      unsigned dims, unsigned stereo_mode);

/* @w XRGB8888 pixels at @in over those at @out, at @alpha of 255 */
void video_views_mix_row(uint32_t *out, const uint32_t *in, unsigned w,
      unsigned alpha);

/* ---- The compositor: what drivers that draw views share ----
 * A driver keeps the GPU objects; the decisions are written once, in
 * gfx/video_views_draw.h, which each driver instantiates with its own
 * types and calls - no function pointers, nothing a driver did by hand
 * costs more. */

/* Per-view shader chains, the driver's, as video_views_draw.h's
 * pick_chains takes them: one set for the preset, one for the stock
 * shader, one for a screen's own file, and a chain per image screen.
 * count is the views the driver last made room for. A chain that could
 * not be made is remembered, with or without a map, until the preset
 * changes or the chains are made again. */
typedef struct video_views_chains
{
   void *preset[RETRO_VIDEO_VIEWS_MAX];
   void *stock[RETRO_VIDEO_VIEWS_MAX];
   void *own[RETRO_VIDEO_VIEWS_MAX];          /* from its screen's file */
   int own_gen[RETRO_VIDEO_VIEWS_MAX];        /* what own[i] was built from */
   uint8_t own_slot[RETRO_VIDEO_VIEWS_MAX];
   void *image[RETRO_VIDEO_SCREENS_MAX];      /* an image screen's chain */
   /* 0: from the main preset. Not the map's image_gen, a picture's. */
   int image_gen[RETRO_VIDEO_SCREENS_MAX];
   uint8_t image_slot[RETRO_VIDEO_SCREENS_MAX];
   unsigned count;
   unsigned stock_nearest;  /* stock[i] samples nearest */
   /* own[i]'s passes that set no filter sample nearest */
   unsigned own_nearest;
   unsigned image_nearest;  /* image[s]'s, built from a file, likewise */
   /* own[i]'s build for the map's slot and generation failed */
   unsigned own_failed;
   /* Views drawn stock while their output can't draw own[i], kept */
   unsigned own_stock;
   unsigned drew_own;       /* views that drew own[i] last frame */
   unsigned drew_preset;    /* views last picked to draw preset[i] */
   bool stock_failed;
   bool preset_failed;
   /* Those without a preset[i] draw stock: a load is to build it */
   bool preset_waits;
} video_views_chains_t;

/* What pick_chains gave: bit i view i, bit s screen s */
typedef struct video_views_picks
{
   unsigned stocked;   /* views given stock[i] */
   unsigned nearest;   /* stock or own views whose screen samples nearest */
   /* Views whose own chain is not built for the map's slot, generation
    * and filter, failed ones included */
   unsigned wanted;
   unsigned images_wanted;   /* placed image screens likewise */
   /* Each image screen's chain; NULL: the stock quad */
   void *image[RETRO_VIDEO_SCREENS_MAX];
} video_views_picks_t;

/* A chain built from a screen's own file, not yet taken */
typedef struct video_views_own_pending
{
   void *chain;
   int gen;
   unsigned slot;
   bool nearest;
   bool image;   /* for an image screen: the picture read whole */
   bool xr;      /* for the headset: read whole, in its format */
} video_views_own_pending_t;

#define VIDEO_VIEWS_OWN_PENDING (RETRO_VIDEO_VIEWS_MAX + RETRO_VIDEO_SCREENS_MAX)

/* Screens' own chains: those built and not yet taken; when each view,
 * and each image screen, began to want one, 0 not, from want_clock; per
 * slot the nearest of the oldest want, and whether it is an image
 * screen's or the headset's, which a load builds for, once want_known.
 * report: the last map's. image_failed: the image screens whose chain
 * from the main preset failed, until it changes; image_later: those that
 * wait for a load to build one. tpl: on drivers that
 * clone views' chains from what a slot's load built (VV_OWN_CLONE), that
 * template per slot, of generation tpl_gen. */
typedef struct video_views_own
{
   video_views_own_pending_t pending[VIDEO_VIEWS_OWN_PENDING];
   unsigned pending_count;
   unsigned want_since[RETRO_VIDEO_VIEWS_MAX];
   unsigned image_want_since[RETRO_VIDEO_SCREENS_MAX];
   unsigned want_clock;
   unsigned want_nearest;
   unsigned want_image;
   unsigned want_xr;
   unsigned want_known;
   unsigned image_failed;
   unsigned image_later;
   struct video_screen_shaders_report *report;
   void *tpl[RETRO_VIDEO_SCREENS_MAX];
   int tpl_gen[RETRO_VIDEO_SCREENS_MAX];
} video_views_own_t;

/* A settle's count per slot: the loads still wanted, the oldest want's
 * since, the lowest generation a chain holds (0 none); and the pending
 * chains some view waits for */
typedef struct video_views_own_tally
{
   unsigned count[RETRO_VIDEO_SCREENS_MAX];
   unsigned oldest[RETRO_VIDEO_SCREENS_MAX];
   int held[RETRO_VIDEO_SCREENS_MAX];
   unsigned claimed;
} video_views_own_tally_t;

/* Whether @map has views past @set's count, which pick_chains can't
 * draw: a frame queued before the count shrank, or a dupe laid out
 * from the map before it. Such a frame keeps the last FALLBACK. */
static INLINE bool video_views_chains_behind(
      const video_views_chains_t *set, const video_views_map_t *map)
{
   return map->num_views > set->count;
}

/* A render target the views draw into: the size it was made at, kept
 * when making it failed so it isn't retried every frame. */
typedef struct video_views_target
{
   unsigned dims;
   bool made;
} video_views_target_t;

/* The dims the menu and widgets lay out at and the fonts size from,
 * while the UI layer is drawn. */
typedef struct video_views_ui_dims
{
   unsigned dims;
   unsigned video_dims;
} video_views_ui_dims_t;

/* The UI drawn once and placed in each eye's area: a map with a layout
 * that asks for it, on a driver that draws views (@allowed). */
static INLINE bool video_views_ui_per_eye(const video_views_map_t *map,
      const video_views_layout_t *layout, bool allowed)
{
   return map->num_views && layout->ui_per_eye && allowed;
}

/* The UI layer is drawn when there is UI to draw. A macro, so what is
 * asked last is asked only when nothing before it answered. */
#define VIDEO_VIEWS_UI_WANTED(layer, menu, msg, statistics, widgets) \
   ((layer) && ((menu) || ((msg) && *(msg)) || (statistics) || (widgets)))

/* @dims and @video_dims moved to the UI layer's size, and back. */
static INLINE void video_views_ui_enter(video_views_ui_dims_t *saved,
      unsigned *dims, unsigned *video_dims, unsigned ui_dims)
{
   saved->dims       = *dims;
   saved->video_dims = *video_dims;
   *dims             = ui_dims;
   *video_dims       = ui_dims;
}

static INLINE void video_views_ui_leave(const video_views_ui_dims_t *saved,
      unsigned *dims, unsigned *video_dims)
{
   *dims       = saved->dims;
   *video_dims = saved->video_dims;
}

RETRO_END_DECLS

#endif
