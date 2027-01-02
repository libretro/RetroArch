/*  RetroArch - A frontend for libretro.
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

/* The views a CPU driver's surface holds, so that the frame redrawn,
 * under the menu or while paused, is shown from there instead of its
 * views being composed again. */

#ifndef _VIDEO_VIEWS_HELD_H
#define _VIDEO_VIEWS_HELD_H

#include <string.h>

#include "video_views.h"
#include "video_frame_held.h"

typedef struct video_views_held
{
   video_frame_held_t frame;   /* held_src NULL: nothing is held */
   const void *target;         /* the pixels they are in */
   unsigned dims;              /* VIDEO_SCALE_PACK, composed at */
   unsigned rot;
   unsigned num_views;
   bool smooth;
   struct retro_video_view views[RETRO_VIDEO_VIEWS_MAX];
   video_views_layout_t layout;
} video_views_held_t;

/* Whether @target holds @frame's views as they would be composed now, at
 * @dims, turned @rot and filtered or not by @smooth */
static INLINE bool video_views_held_is(const video_views_held_t *held,
      const void *target, unsigned dims, unsigned rot, bool smooth,
      const void *frame, unsigned frame_dims, unsigned pitch,
      const video_frame_info_t *info)
{
   return held->frame.held_src
      && held->target    == target
      && held->dims      == dims
      && held->rot       == rot
      && held->smooth    == smooth
      && held->num_views == info->views.num_views
      && !memcmp(held->views, info->views.views,
            held->num_views * sizeof(held->views[0]))
      && video_views_layout_same(&held->layout, &info->views_layout)
      && video_frame_held_is(&held->frame, frame, frame_dims, pitch, info);
}

/* @frame's views went into @target; a NULL @frame when something else
 * did, or went over them */
static INLINE void video_views_held_set(video_views_held_t *held,
      const void *target, unsigned dims, unsigned rot, bool smooth,
      const void *frame, unsigned frame_dims, unsigned pitch,
      const video_frame_info_t *info)
{
   video_frame_held_set(&held->frame, frame, frame_dims, pitch, info);
   if (!held->frame.held_src)
      return;
   held->target    = target;
   held->dims      = dims;
   held->rot       = rot;
   held->smooth    = smooth;
   held->num_views = info->views.num_views;
   memcpy(held->views, info->views.views,
         held->num_views * sizeof(held->views[0]));
   video_views_layout_copy(&held->layout, &info->views_layout);
}

#endif
