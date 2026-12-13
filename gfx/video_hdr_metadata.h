#ifndef VIDEO_HDR_METADATA_H
#define VIDEO_HDR_METADATA_H

#include <string.h>
#include <retro_inline.h>
#include <libretro.h>

#include "video_defines.h"

typedef struct video_hdr_metadata_snapshot
{
   float paper_white_nits;
   float max_nits;
   unsigned output_mode;
   unsigned expand_gamut;
   unsigned display_dims;  /* VIDEO_SCALE_PACK pixels, 0 when unknown */
   unsigned display_mm;    /* VIDEO_SCALE_PACK millimetres */
   uint32_t source_formats;
} video_hdr_metadata_snapshot_t;

typedef struct video_hdr_values
{
   float paper_white_nits;
   float menu_nits;
   unsigned mode;            /* video_hdr_mode's: 0 Off, 1 HDR10, 2 scRGB */
} video_hdr_values_t;

static INLINE bool video_hdr_metadata_query(unsigned cmd, void *data,
      const video_hdr_metadata_snapshot_t *snapshot)
{
   struct retro_hdr_metadata hdr;
   unsigned header[2];
   unsigned size;
   if (!data || !snapshot)
      return false;
   if (cmd == RETRO_ENVIRONMENT_GET_HDR_METADATA)
      size = sizeof(struct retro_hdr_metadata);
   else if (cmd == RETRO_ENVIRONMENT_GET_DISPLAY_METADATA)
      size = sizeof(struct retro_display_metadata);
   else
      return false;
   /* Both queries start with the same caller-owned version/size header. */
   memcpy(header, data, sizeof(header));
   if (header[0] != 1 || header[1] < size)
      return false;

   memset(&hdr, 0, sizeof(hdr));
   hdr.version           = 1;
   hdr.size              = sizeof(hdr);
   hdr.output_mode       = snapshot->output_mode <= 2
      ? snapshot->output_mode : 0;
   hdr.source_formats    = snapshot->source_formats;
   hdr.paper_white_nits  = snapshot->paper_white_nits;
   hdr.max_nits          = snapshot->max_nits;
   hdr.expand_gamut      = snapshot->expand_gamut;
   if (hdr.output_mode)
   {
      hdr.color_primaries   = hdr.output_mode == 1 ? 9 : 1;
      hdr.transfer_function = hdr.output_mode == 1 ? 16 : 8;
      hdr.passthrough       = (snapshot->source_formats
            & RETRO_HDR_SOURCE_FORMAT_HDR10_2101010) != 0;
   }
   if (cmd == RETRO_ENVIRONMENT_GET_HDR_METADATA)
      memcpy(data, &hdr, sizeof(hdr));
   else
   {
      struct retro_display_metadata display;
      memset(&display, 0, sizeof(display));
      display.version = 1;
      display.size    = sizeof(display);
      display.geo.native_width  = VIDEO_SCALE_W(snapshot->display_dims);
      display.geo.native_height = VIDEO_SCALE_H(snapshot->display_dims);
      display.geo.width_mm      = VIDEO_SCALE_W(snapshot->display_mm);
      display.geo.height_mm     = VIDEO_SCALE_H(snapshot->display_mm);
      memcpy(&display.hdr, &hdr, sizeof(hdr));
      memcpy(data, &display, sizeof(display));
   }
   return true;
}

/* Why an output's HDR differs from what was asked */
enum video_hdr_reason
{
   VIDEO_HDR_REASON_NONE = 0,
   /* The asked mode is not offered; the other HDR mode is */
   VIDEO_HDR_REASON_NOT_AVAILABLE,
   /* The display or OS has HDR off */
   VIDEO_HDR_REASON_DISPLAY_SDR,
   /* This path cannot do HDR */
   VIDEO_HDR_REASON_NOT_SUPPORTED
};

/* An output's HDR outcome, 0 for none reported: the set bit, the mode
 * made, the mode asked, the display ordinal (screen windows; 0 none),
 * then for each ask (0 Off, 1 HDR10, 2 scRGB) the mode it makes and a
 * video_hdr_reason. Bits 0-20, so a positive int. */
#define VIDEO_HDR_OUTCOME_SET            1u
#define VIDEO_HDR_OUTCOME_MADE(w)        (((w) >> 1) & 3u)
#define VIDEO_HDR_OUTCOME_ASKED(w)       (((w) >> 3) & 3u)
#define VIDEO_HDR_OUTCOME_ORDINAL(w)     (((w) >> 5) & 15u)
#define VIDEO_HDR_OUTCOME_MODE(w, ask)   (((w) >> (9 + 4 * (ask))) & 3u)
#define VIDEO_HDR_OUTCOME_REASON(w, ask) (((w) >> (11 + 4 * (ask))) & 3u)

/* SET, @made, @asked; ask 0 makes SDR with no reason; ask a (1, 2)
 * makes 0 with @why when @why is not NONE, else @hdr10_makes /
 * @scrgb_makes with NONE when that is a, NOT_AVAILABLE when it is the
 * other HDR mode, NOT_SUPPORTED when 0 */
static INLINE unsigned video_hdr_outcome_table(unsigned made,
      unsigned asked, unsigned hdr10_makes, unsigned scrgb_makes,
      unsigned why)
{
   unsigned a;
   unsigned word = VIDEO_HDR_OUTCOME_SET | ((made & 3u) << 1)
      | ((asked & 3u) << 3);
   for (a = 1; a <= 2; a++)
   {
      unsigned makes  = (a == 1 ? hdr10_makes : scrgb_makes) & 3u;
      unsigned reason = why & 3u;
      if (reason != VIDEO_HDR_REASON_NONE)
         makes = 0;
      else if (makes != a)
         reason = makes ? VIDEO_HDR_REASON_NOT_AVAILABLE
            : VIDEO_HDR_REASON_NOT_SUPPORTED;
      word |= (makes << (9 + 4 * a)) | (reason << (11 + 4 * a));
   }
   return word;
}

/* The reason no ask got HDR: NONE where @hdr_ok, DISPLAY_SDR where
 * @display_state (a video_hdr_display_state) is SDR, else
 * NOT_SUPPORTED */
static INLINE unsigned video_hdr_outcome_why(bool hdr_ok,
      unsigned display_state)
{
   if (hdr_ok)
      return VIDEO_HDR_REASON_NONE;
   if (display_state == VIDEO_HDR_DISPLAY_SDR)
      return VIDEO_HDR_REASON_DISPLAY_SDR;
   return VIDEO_HDR_REASON_NOT_SUPPORTED;
}

/* @word with @ordinal (0..15, else 0) in bits 5-8; 0 stays 0 */
static INLINE unsigned video_hdr_outcome_on(unsigned word,
      unsigned ordinal)
{
   if (!word)
      return 0;
   return (word & ~(15u << 5)) | ((ordinal <= 15 ? ordinal : 0) << 5);
}

#endif
