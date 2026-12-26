/* The D3D9 drivers' ring of frame textures, their shipping choice of what
 * to upload: a new frame goes into the next slot; the cached frame redrawn
 * is drawn from the slot that holds it, the ring where it was after; any
 * other frame, size or pitch, a preset that reads earlier frames, other
 * pixels in a buffer of the threaded wrapper's and a ring made again have
 * it uploaded. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_miscellaneous.h>
#include <gfx/video_defines.h>

#define TEXTURES 8
#define TEXTURESMASK (TEXTURES - 1)
typedef struct tex { unsigned size; } *LPDIRECT3DTEXTURE9;
typedef void *LPDIRECT3DDEVICE9;
typedef void *LPDIRECT3DVERTEXBUFFER9;
typedef struct { int unused; } D3DVIEWPORT9;
typedef struct { int Format; } D3DSURFACE_DESC;
typedef struct { int unused; } d3d9_sw_fb_t;
struct d3d9_bound_slots { int unused; };
struct lut_info;
struct shader_pass
{
   LPDIRECT3DTEXTURE9 tex;
   unsigned last_dims;
   struct { unsigned tex_dims; } info;
};

static bool wrapper;
static struct tex made[TEXTURES * 2];
static unsigned made_count, kept_count;
static bool video_driver_thread_wrapper_active(void) { return wrapper; }
static int make_tex(LPDIRECT3DTEXTURE9 *out)
{
   if (made_count >= TEXTURES * 2)
      return -1;
   *out = &made[made_count++];
   return 0;
}
#undef FAILED
#define FAILED(x) ((x) < 0)
#define GFX_INSTR_INC(x) (kept_count++)
#define IDirect3DTexture9_GetLevelDesc(t, l, d) ((d)->Format = 0)
#define d3d9_tex_create(dev, w, h, levels, usage, fmt, out) make_tex(out)
#define d3d9_sw_fb_release(fb, t) ((void)(t))
#define next_pow2(x) (x)

/* The drivers' shared check, over a frame info of what it reads */
#define RARCH_VIDEO_DRIVER_H__
#define __GFX_INSTRUMENT_H
typedef struct { bool frame_repeat; uint32_t frame_pixels_id; } video_frame_info_t;
#include "gfx/video_frame_held.h"

#include "kept_frame_d3d9.inc"

static unsigned failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %u: %s\n", \
   (unsigned)__LINE__, #x); failures++; } } while (0)

static uint32_t pixels_id;

/* A frame drawn: whether it was uploaded, and from which slot */
static bool draw(chain_t *c, const void *frame, unsigned dims,
      unsigned pitch, bool repeat, unsigned *slot)
{
   video_frame_info_t info;
   bool up;
   info.frame_repeat    = repeat;
   info.frame_pixels_id = pixels_id;
   up          = keep_frame(c, frame, dims, pitch, &info) != NULL;
   *slot       = c->prev.ptr;
   c->prev.ptr = (c->prev.ptr + 1) & TEXTURESMASK;
   return up;
}

int main(int argc, char **argv)
{
   static chain_t c;
   static struct shader_pass pass;
   static uint8_t a[64], b[64];
   unsigned i, first, slot, ptr;
   unsigned dims = VIDEO_SCALE_PACK(4, 4);

   pass.info.tex_dims = VIDEO_SCALE_PACK(8, 8);
   c.passes           = &pass;

   /* Past the ring's end, so a step back has to wrap */
   for (i = 0; i < TEXTURES + 1; i++)
   {
      CHECK(draw(&c, a, dims, 16, false, &first) && first == (i & TEXTURESMASK));
      ptr = c.prev.ptr;
      CHECK(!draw(&c, a, dims, 16, true, &slot));
      CHECK(!draw(&c, a, dims, 16, true, &slot));
      CHECK(slot == first && c.prev.ptr == ptr);
   }
   CHECK(kept_count == 2 * (TEXTURES + 1));
   /* The core's buffer again, but a new frame in it */
   CHECK(draw(&c, a, dims, 16, false, &slot) && slot != first);
   /* Another frame, size or pitch */
   CHECK(draw(&c, b, dims, 16, true, &slot));
   CHECK(draw(&c, b, VIDEO_SCALE_PACK(4, 2), 16, true, &slot));
   CHECK(draw(&c, b, VIDEO_SCALE_PACK(4, 2), 32, true, &slot));
   CHECK(!draw(&c, b, VIDEO_SCALE_PACK(4, 2), 32, true, &slot));
   /* The ring made again for a larger frame holds nothing */
   CHECK(fit_frame(&c, 16, 16) && made_count == TEXTURES);
   CHECK(draw(&c, b, VIDEO_SCALE_PACK(4, 2), 32, true, &slot));
   /* A preset that reads earlier frames sees every redraw as one */
   c.prev.sampled = true;
   CHECK(draw(&c, b, VIDEO_SCALE_PACK(4, 2), 32, true, &slot));
   c.prev.sampled = false;
   /* The wrapper's buffers are filled again: kept by the pixels' id,
    * and never without one */
   wrapper = true;
   CHECK(draw(&c, a, dims, 16, false, &slot));
   CHECK(draw(&c, a, dims, 16, true, &slot));
   pixels_id = 1;
   CHECK(draw(&c, a, dims, 16, false, &slot));
   CHECK(!draw(&c, a, dims, 16, true, &slot));
   CHECK(!draw(&c, a, dims, 16, false, &slot));
   pixels_id = 2;
   CHECK(draw(&c, a, dims, 16, true, &slot));

   if (failures)
      return 1;
   printf("kept_frame_d3d9 (%s): OK\n", argc > 1 ? argv[1] : "");
   return 0;
}
