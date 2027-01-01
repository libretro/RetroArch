#ifndef GFX_MEDIA_LAYOUT_H
#define GFX_MEDIA_LAYOUT_H

/* Stable slots independent of the playback provider's optional actions. */
enum gfx_media_slot
{
   MEDIA_SLOT_PLAY, MEDIA_SLOT_BACK, MEDIA_SLOT_FORWARD, MEDIA_SLOT_STOP,
   MEDIA_SLOT_PREVIOUS, MEDIA_SLOT_NEXT, MEDIA_SLOT_SETTINGS,
   MEDIA_SLOT_AUDIO, MEDIA_SLOT_CC, MEDIA_SLOT_SHADER,
   MEDIA_SLOT_TIMELINE, MEDIA_SLOT_CLOCK, MEDIA_SLOT_TRACK,
   MEDIA_SLOT_SHORTCUT, MEDIA_SLOT_SHORTCUT_2, MEDIA_SLOT_SHORTCUT_3,
   MEDIA_SLOT_COUNT = MEDIA_SLOT_SHORTCUT + 32
};
#define MEDIA_SHORTCUTS (MEDIA_SLOT_COUNT - MEDIA_SLOT_SHORTCUT)

/* The first 32 shortcuts retain their ordinary settings entries.
 * The editor packs a 12-bit element index into its published state. */
#define MEDIA_SLOT_LIMIT 4096
#define MEDIA_APPEARANCE_MASK 0xffff
typedef struct gfx_media_shortcut
{
   unsigned placement, binding, appearance;
} gfx_media_shortcut_t;

#endif
