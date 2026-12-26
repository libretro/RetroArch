/* The D3D8 frame texture lent to a core, its shipping functions against
 * a stand-in managed texture: the loan locks only the size asked for and
 * hands out the texture's own memory at its pitch; a frame pushed from
 * the loan goes up with no copy, unlocked once, the texture cleared past
 * it only when its size changed; a redraw of that frame touches nothing;
 * a frame from elsewhere is copied in under a lock of its rectangle only,
 * but not for the cached frame's redraw, whose texture still holds it;
 * a loan the core did not push being given back first; a loan larger
 * than a held one is taken again, and none past the texture or while it
 * is to be restored. A frame pushed from anywhere inside the loan, at any
 * pitch, ends in the texture's corner with nothing but black past it; so
 * it does when views read it first and a redraw without them follows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <libretro.h>
#include <gfx/video_defines.h>

typedef long LONG;
typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { int Pitch; void *pBits; } D3DLOCKED_RECT;
#define D3D_OK 0
#define D3DLOCK_NOSYSLOCK 0x800
#define D3DLOCK_READONLY 0x10

/* A managed texture: 64x32 texels of 4 bytes, pitch 256 */
typedef struct
{
   uint8_t mem[256 * 32];
   unsigned locks, unlocks;
   int locked;
   bool whole;
   RECT rect;
} tex_t;
typedef tex_t *LPDIRECT3DTEXTURE8;
typedef void *LPDIRECT3DDEVICE8;
typedef void *LPDIRECT3DVERTEXBUFFER8;
typedef struct video_info video_info_t;

static int lock_rect(tex_t *t, D3DLOCKED_RECT *lr, const RECT *r)
{
   if (t->locked)
      return -1;
   t->locked = 1;
   t->locks++;
   t->whole  = !r;
   if (r)
      t->rect = *r;
   lr->pBits = t->mem;
   lr->Pitch = 256;
   return D3D_OK;
}
static void unlock_rect(tex_t *t)
{
   if (t->locked)
      t->unlocks++;
   t->locked = 0;
}
#define IDirect3DTexture8_LockRect(t, level, lr, r, flags) lock_rect(t, lr, r)
#define IDirect3DTexture8_UnlockRect(t, level) unlock_rect(t)
#define IDirect3DDevice8_SetTexture(dev, stage, t) ((void)(dev), (void)(t))

static bool wrapper;
static bool video_driver_thread_wrapper_active(void) { return wrapper; }
#define GFX_INSTR_INC(x) ((void)0)

/* The drivers' shared check, over a frame info of what it reads */
#define RARCH_VIDEO_DRIVER_H__
#define __GFX_INSTRUMENT_H
typedef struct { bool frame_repeat; uint32_t frame_pixels_id; } video_frame_info_t;
#include "gfx/video_frame_held.h"

#include "sw_lend_d3d8.inc"

static video_frame_info_t fresh, redraw = { true, 0 };

static unsigned failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %u: %s\n", \
   (unsigned)__LINE__, #x); failures++; } } while (0)

static bool lend(d3d8_video_t *d3d, unsigned w, unsigned h,
      struct retro_framebuffer *fb)
{
   memset(fb, 0, sizeof(*fb));
   fb->width  = w;
   fb->height = h;
   return d3d8_get_current_software_framebuffer(d3d, fb);
}

static uint8_t px(unsigned seed, unsigned x, unsigned y)
{
   return (uint8_t)(1 + (seed * 31 + y * 57 + x * 7) % 255);
}

/* The texture holds @seed's frame in its corner and black past it */
static bool holds(const tex_t *t, unsigned seed, unsigned row, unsigned h)
{
   unsigned x, y;
   for (y = 0; y < 32; y++)
      for (x = 0; x < 256; x++)
         if (t->mem[y * 256 + x] != ((y < h && x < row) ? px(seed, x, y) : 0))
            return false;
   return true;
}

/* A loan drawn over whole, a frame of @seed in it at @off and @pitch */
static uint8_t *push(d3d8_video_t *d3d, unsigned lw, unsigned lh,
      unsigned seed, size_t off, unsigned pitch, unsigned row, unsigned h)
{
   struct retro_framebuffer fb;
   unsigned x, y;
   if (!lend(d3d, lw, lh, &fb))
      return NULL;
   for (y = 0; y < lh; y++)
      memset((uint8_t*)fb.data + y * 256, 0xEE, lw * 4);
   for (y = 0; y < h; y++)
      for (x = 0; x < row; x++)
         ((uint8_t*)fb.data)[off + (size_t)y * pitch + x] = px(seed, x, y);
   return (uint8_t*)fb.data + off;
}

static void windows(void)
{
   static tex_t tex;
   d3d8_renderchain_t chain;
   d3d8_video_t d3d;
   unsigned seed = 1, n;
   uint8_t *frame = NULL;

   memset(&chain, 0, sizeof(chain));
   chain.tex            = &tex;
   chain.tex_dims       = VIDEO_SCALE_PACK(64, 32);
   chain.pixel_size     = 4;
   d3d.renderchain_data = &chain;
   d3d.needs_restore    = false;
   srand(1);
   for (n = 0; n < 20000 && !failures; n++, seed++)
   {
      /* A window of the loan, its rows packed, or every other row */
      unsigned lw = 1 + rand() % 64, lh = 1 + rand() % 32;
      unsigned w  = 1 + rand() % lw, h  = 1 + rand() % lh;
      unsigned pitch = 256, x = rand() % (lw - w + 1), src_pitch;
      unsigned y = rand() % (lh - h + 1), locks;
      bool locked, viewed = rand() % 3 == 0;
      size_t off;
      const uint8_t *src;
      switch (rand() % 3)
      {
         case 0:
            pitch = w * 4 + 4 * (rand() % 3);
            if (pitch > 256)
               pitch = 256;
            break;
         case 1:
            h     = (h + 1) / 2;
            pitch = 512;
            break;
         default:
            break;
      }
      off = (size_t)y * 256 + x * 4;
      if (off + (size_t)(h - 1) * pitch + w * 4 > (lh - 1) * 256u + lw * 4)
         continue;
      if (rand() % 8 == 0)
      {
         /* Left open across a dupe */
         push(&d3d, lw, lh, seed, 0, 256, 4, 1);
         if (viewed)
            d3d8_sw_fb_read_end(&chain, NULL, 0, 0, 0, false);
      }
      frame = push(&d3d, lw, lh, seed, off, pitch, w * 4, h);
      CHECK(frame != NULL);
      if (viewed)
      {
         unsigned k, i;
         /* Read where it lies, on the frame and on its redraw */
         for (k = 0; k < 2; k++)
         {
            src_pitch = pitch;
            src = d3d8_sw_fb_read_begin(&chain, frame, &src_pitch, &locked);
            CHECK(locked == (k == 1) && src_pitch == pitch);
            for (i = 0; i < h; i++)
               CHECK(     src[(size_t)i * src_pitch] == px(seed, 0, i)
                     && src[(size_t)i * src_pitch + w * 4 - 1]
                        == px(seed, w * 4 - 1, i));
            d3d8_sw_fb_read_end(&chain, frame, w, h, pitch, locked);
            CHECK(!tex.locked && !chain.lent && chain.held == frame);
         }
      }
      d3d8_blit_to_texture(&chain, frame, w, h, pitch,
            viewed ? &redraw : &fresh);
      CHECK(!tex.locked && chain.held == frame);
      CHECK(holds(&tex, seed, w * 4, h));
      /* The redraw touches nothing, and views then read the corner */
      locks = tex.locks;
      d3d8_blit_to_texture(&chain, frame, w, h, pitch, &redraw);
      CHECK(tex.locks == locks);
      src_pitch = pitch;
      src = d3d8_sw_fb_read_begin(&chain, frame, &src_pitch, &locked);
      CHECK(locked && src == tex.mem && src_pitch == 256);
      d3d8_sw_fb_read_end(&chain, frame, w, h, pitch, locked);
      d3d8_blit_to_texture(&chain, frame, w, h, pitch, &redraw);
      CHECK(holds(&tex, seed, w * 4, h));
      if (failures)
         fprintf(stderr, "loan %ux%u frame %ux%u at %u pitch %u\n",
               lw, lh, w, h, (unsigned)off, pitch);
   }
}

int main(void)
{
   static tex_t tex;
   static uint8_t own[40 * 4 * 20];
   d3d8_renderchain_t chain;
   d3d8_video_t d3d;
   struct retro_framebuffer fb;
   unsigned locks;

   memset(&chain, 0, sizeof(chain));
   chain.tex        = &tex;
   chain.tex_dims   = VIDEO_SCALE_PACK(64, 32);
   chain.pixel_size = 4;
   d3d.renderchain_data = &chain;
   d3d.needs_restore    = false;

   /* Not past the texture, nor while it is to be restored */
   CHECK(!lend(&d3d, 65, 10, &fb));
   d3d.needs_restore = true;
   CHECK(!lend(&d3d, 40, 20, &fb));
   d3d.needs_restore = false;

   /* The loan: the texture's memory, locked over the size asked for */
   CHECK(lend(&d3d, 40, 20, &fb));
   CHECK(fb.data == tex.mem && fb.pitch == 256);
   CHECK(fb.format == RETRO_PIXEL_FORMAT_XRGB8888);
   CHECK(tex.locked && !tex.whole && tex.rect.right == 40 && tex.rect.bottom == 20);
   /* asked again, the same loan */
   locks = tex.locks;
   CHECK(lend(&d3d, 40, 20, &fb) && tex.locks == locks);

   /* The core writes; pushed from the loan: no copy, unlocked once, the
    * texture cleared past the frame for its new size */
   memset(tex.mem + 256 * 25, 0xAB, 256);
   memset(fb.data, 0x11, 40 * 4);
   d3d8_blit_to_texture(&chain, fb.data, 40, 20, fb.pitch, &fresh);
   CHECK(!tex.locked && !chain.lent && chain.held == tex.mem);
   CHECK(tex.mem[0] == 0x11 && tex.mem[256 * 25] == 0);
   CHECK(tex.mem[40 * 4] == 0);
   /* drawn again (a redraw): nothing locked, nothing written */
   locks = tex.locks;
   d3d8_blit_to_texture(&chain, tex.mem, 40, 20, 256, &fresh);
   CHECK(tex.locks == locks && tex.mem[0] == 0x11);

   /* The next loan at the same size: no clearing past it */
   CHECK(lend(&d3d, 40, 20, &fb) && !chain.held);
   memset(tex.mem + 256 * 25, 0xCD, 4);
   d3d8_blit_to_texture(&chain, fb.data, 40, 20, fb.pitch, &fresh);
   CHECK(tex.unlocks == tex.locks && tex.mem[256 * 25] == 0xCD);

   /* A frame from elsewhere with a loan out: the loan given back, the
    * frame copied under a lock of its rectangle only */
   CHECK(lend(&d3d, 40, 20, &fb));
   memset(own, 0x22, sizeof(own));
   d3d8_blit_to_texture(&chain, own, 40, 20, 40 * 4, &fresh);
   CHECK(!tex.locked && !chain.lent && !chain.held);
   CHECK(!tex.whole && tex.rect.right == 40 && tex.rect.bottom == 20);
   CHECK(tex.mem[0] == 0x22 && tex.mem[256 * 19 + 159] == 0x22);
   CHECK(tex.mem[256 * 25] == 0);
   /* the same frame again: copied again, it may have changed */
   locks = tex.locks;
   d3d8_blit_to_texture(&chain, own, 40, 20, 40 * 4, &fresh);
   CHECK(tex.locks == locks + 1);
   /* the cached frame redrawn: the texture still holds it */
   d3d8_blit_to_texture(&chain, own, 40, 20, 40 * 4, &redraw);
   CHECK(tex.locks == locks + 1 && tex.mem[0] == 0x22);
   /* at another pitch or size it does not */
   d3d8_blit_to_texture(&chain, own, 20, 10, 40 * 4, &redraw);
   CHECK(tex.locks > locks + 1);
   locks = tex.locks;
   d3d8_blit_to_texture(&chain, own, 20, 10, 20 * 4, &redraw);
   CHECK(tex.locks == locks + 1);
   /* nor once it was lent and given back */
   CHECK(lend(&d3d, 20, 10, &fb));
   memset(fb.data, 0x33, 20 * 4);
   d3d8_blit_to_texture(&chain, own, 20, 10, 20 * 4, &redraw);
   CHECK(tex.mem[0] == 0x22);
   /* the wrapper fills its buffers again: copied without the pixels' id */
   wrapper = true;
   d3d8_blit_to_texture(&chain, own, 20, 10, 20 * 4, &fresh);
   locks = tex.locks;
   d3d8_blit_to_texture(&chain, own, 20, 10, 20 * 4, &redraw);
   CHECK(tex.locks == locks + 1);
   /* and once for each with one */
   redraw.frame_pixels_id = 1;
   d3d8_blit_to_texture(&chain, own, 20, 10, 20 * 4, &redraw);
   CHECK(tex.locks == locks + 2);
   d3d8_blit_to_texture(&chain, own, 20, 10, 20 * 4, &redraw);
   CHECK(tex.locks == locks + 2);
   redraw.frame_pixels_id = 2;
   d3d8_blit_to_texture(&chain, own, 20, 10, 20 * 4, &redraw);
   CHECK(tex.locks == locks + 3);
   redraw.frame_pixels_id = 0;
   wrapper = false;

   /* A bigger loan than the one out: taken again */
   CHECK(lend(&d3d, 20, 10, &fb));
   locks = tex.locks;
   CHECK(lend(&d3d, 40, 20, &fb) && tex.locks == locks + 1);
   CHECK(tex.unlocks + 1 == tex.locks && tex.rect.right == 40);
   d3d8_sw_fb_unlock(&chain);

   /* 16-bit */
   chain.pixel_size = 2;
   CHECK(lend(&d3d, 10, 10, &fb) && fb.format == RETRO_PIXEL_FORMAT_RGB565);
   d3d8_sw_fb_unlock(&chain);
   CHECK(!tex.locked);

   windows();

   if (failures)
      return 1;
   puts("sw_lend_d3d8: OK");
   return 0;
}
