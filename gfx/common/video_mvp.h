/* Column-major transforms for the video drivers. */
#ifndef VIDEO_MVP_H
#define VIDEO_MVP_H

#include <retro_inline.h>

#define VIDEO_MVP_IDENTITY {{ 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 }}

/* Screen rotations are whole quarter turns. Keep axis-aligned edges exact. */
static INLINE void video_mvp_quarter_turn(unsigned turn, float *cosine, float *sine)
{
   static const float axis[4] = { 1, 0, -1, 0 };
   *cosine = axis[turn & 3u];
   *sine   = axis[(turn - 1u) & 3u];
}

/* All drivers project the unit square with depth bounds [-1, 1]. */
static INLINE void video_mvp_unit(float *out, int flip_y)
{
   out[0]  = 2.0f;
   out[1]  = out[2] = out[3] = out[4] = 0.0f;
   out[5]  = flip_y ? -2.0f : 2.0f;
   out[6]  = out[7] = out[8] = out[9] = 0.0f;
   out[10] = -1.0f;
   out[11] = 0.0f;
   out[12] = -1.0f;
   out[13] = flip_y ? 1.0f : -1.0f;
   out[14] = 0.0f;
   out[15] = 1.0f;
}

/* Left-multiply an orthographic projection by a 2D affine transform.
 * The drivers' screen rotation flattens Z, while view placement keeps it. */
static INLINE void video_mvp_affine(float *out, const float *p,
      float xx, float xy, float yx, float yy, float tx, float ty, int keep_z)
{
   out[0]  = xx * p[0];
   out[1]  = yx * p[0];
   out[2]  = out[3] = 0.0f;
   out[4]  = xy * p[5];
   out[5]  = yy * p[5];
   out[6]  = out[7] = out[8] = out[9] = 0.0f;
   out[10] = keep_z ? p[10] : 0.0f;
   out[11] = 0.0f;
   out[12] = xx * p[12] + xy * p[13] + tx;
   out[13] = yx * p[12] + yy * p[13] + ty;
   out[14] = keep_z ? p[14] : 0.0f;
   out[15] = 1.0f;
}

/* Borrow the mesh matrix and write each projected column directly to
 * the uniform buffer. Vulkan flips Y in homogeneous coordinates. */
static INLINE void video_mvp_unit_mesh(float *out, const float *mesh, int flip_y)
{
   unsigned i;
   for (i = 0; i < 16; i += 4)
   {
      float w    = mesh[i + 3];
      float y    = flip_y ? w - mesh[i + 1] : mesh[i + 1];
      out[i]     = 2.0f * mesh[i] - w;
      out[i + 1] = 2.0f * y - w;
      out[i + 2] = -mesh[i + 2];
      out[i + 3] = w;
   }
}

#endif
