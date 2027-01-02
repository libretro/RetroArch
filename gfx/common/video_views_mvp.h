/* View placement for drivers using an upright unit projection. */
#ifndef VIDEO_VIEWS_MVP_H
#define VIDEO_VIEWS_MVP_H

#include <gfx/math/matrix_types.h>
#include "../video_views.h"
#include "video_mvp.h"

static INLINE const math_matrix_4x4 *video_views_turn_mvp(
      const math_matrix_4x4 *base, unsigned turn)
{
   static const math_matrix_4x4 rotated[3] = {
      {{ 0, 2,0,0, -2, 0,0,0,  0,0,-1,0,  1,-1,0,1 }},
      {{-2, 0,0,0,  0,-2,0,0,  0,0,-1,0,  1, 1,0,1 }},
      {{ 0,-2,0,0,  2, 0,0,0,  0,0,-1,0, -1, 1,0,1 }}
   };
   turn &= 3u;
   return turn ? &rotated[turn - 1] : base;
}

/* The cut describes a rectangle after the turn, in normalized units. */
static INLINE const math_matrix_4x4 *video_views_member_mvp(
      const math_matrix_4x4 *base,
      const video_views_placement_t *p, math_matrix_4x4 *mvp)
{
   unsigned turn = VIDEO_VIEWS_PLACEMENT_TURN(p->flags);
   if (!(p->flags & VIDEO_VIEWS_PLACEMENT_CUT))
      return video_views_turn_mvp(base, turn);
   {
      static const float xy[4][2] = {{1,0}, {0,1}, {-1,0}, {0,-1}};
      float c = xy[turn][0];
      float s = xy[turn][1];
      video_mvp_affine(mvp->data, base->data,
            c / p->src.width, -s / p->src.width,
            s / p->src.height, c / p->src.height,
            (1.0f - 2.0f * p->src.x) / p->src.width - 1.0f,
            (2.0f * p->src.y - 1.0f) / p->src.height + 1.0f, 1);
   }
   return mvp;
}

#endif
