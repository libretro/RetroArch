/* Column-major transforms for the video drivers. */
#ifndef VIDEO_MVP_H
#define VIDEO_MVP_H

#include <retro_inline.h>

#define VIDEO_MVP_IDENTITY {{ 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 }}

static INLINE void video_mvp_ortho(float *out, float left, float right,
      float bottom, float top, float znear, float zfar)
{
   float dx = right - left;
   float dy = top - bottom;
   float dz = zfar - znear;
   out[0]  = 2.0f / dx;
   out[1]  = out[2] = out[3] = out[4] = 0.0f;
   out[5]  = 2.0f / dy;
   out[6]  = out[7] = out[8] = out[9] = 0.0f;
   out[10] = -2.0f / dz;
   out[11] = 0.0f;
   out[12] = -(left + right) / dx;
   out[13] = -(top + bottom) / dy;
   out[14] = -(zfar + znear) / dz;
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
static INLINE void video_mvp_mesh(float *out, const float *p,
      const float *mesh, int flip_y)
{
   float sx = p[0], sy = p[5], sz = p[10];
   float tx = p[12], ty = p[13], tz = p[14];
   unsigned i;
   for (i = 0; i < 16; i += 4)
   {
      float w    = mesh[i + 3];
      float y    = flip_y ? w - mesh[i + 1] : mesh[i + 1];
      out[i]     = sx * mesh[i]     + tx * w;
      out[i + 1] = sy * y           + ty * w;
      out[i + 2] = sz * mesh[i + 2] + tz * w;
      out[i + 3] = w;
   }
}

/* The fixed [0,1] projection used by Direct3D and Switch. */
static INLINE void video_mvp_unit_mesh(float *out, const float *mesh)
{
   unsigned i;
   for (i = 0; i < 16; i += 4)
   {
      float w    = mesh[i + 3];
      out[i]     = 2.0f * mesh[i] - w;
      out[i + 1] = 2.0f * mesh[i + 1] - w;
      out[i + 2] = -mesh[i + 2];
      out[i + 3] = w;
   }
}

#endif
