#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <gfx/scaler/pixconv.h>

#define FAILED(hr) ((hr) < 0)
#define SUCCEEDED(hr) (!FAILED(hr))
#define VIDEO_SCALE_PACK(w,h) (((w) << 16) | (h))
#define VIDEO_SCALE_W(d) ((d) >> 16)
#define VIDEO_SCALE_H(d) ((d) & 65535)
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define D3DLOCK_NOSYSLOCK 1
#define D3DLOCK_READONLY 2
#define D3DBACKBUFFER_TYPE_MONO 0
#define D3D9_XRGB8888_FORMAT 0
#define D3D9_ARGB8888_FORMAT 0
#define D3DPOOL_SYSTEMMEM 0
#define D3DUSAGE_AUTOGENMIPMAP 1
#define TEXTURE_FILTER_MIPMAP_LINEAR 1
#define TEXTURE_FILTER_MIPMAP_NEAREST 2
typedef int D3DFORMAT;
typedef struct object { unsigned refs; } *LPDIRECT3DTEXTURE9;
typedef LPDIRECT3DTEXTURE9 LPDIRECT3DSURFACE9;
typedef void *LPDIRECT3DDEVICE9;
typedef struct { int Pitch; void *pBits; } D3DLOCKED_RECT;
struct Vertex { float x,y,z,u,v; uint32_t color; };
struct shader_pass
{
   unsigned last_dims;
   struct { unsigned tex_dims; } info;
   void *vertex_buf;
};
typedef struct
{
   LPDIRECT3DDEVICE9 dev;
   LPDIRECT3DSURFACE9 read_dest, read_surface;
   unsigned read_dims;
   bool read_recording;
   struct menu { LPDIRECT3DTEXTURE9 tex; float alpha_mod; } *menu;
   struct { unsigned full_dims; } vp;
   struct { unsigned X,Y,Width,Height; } out_vp;
} d3d9_video_t;
struct texture_image { unsigned width,height; const uint32_t *pixels; };
struct d3d9_texture_info { unsigned type; void *userdata; void *data; };
#define D3DLOCK_DISCARD 0x2000
typedef unsigned UINT;
static unsigned locks, unlocks, draws, fail_lock;
static uint32_t memory[16];
static struct Vertex vertices[4];
static struct object tex, back_surface, read_surface;
typedef struct { int unused; } *LPDIRECT3DVERTEXBUFFER9;
static int vertex_lock(void *vb, unsigned off, unsigned size, void **p, unsigned flags)
{
   (void)vb; (void)off; (void)size;
   /* the last frames' draws may still read it */
   assert(flags == D3DLOCK_DISCARD);
   locks++; *p=vertices; return fail_lock ? -1 : 0;
}
#define IDirect3DVertexBuffer9_Lock vertex_lock
#define IDirect3DVertexBuffer9_Unlock(vb) (++unlocks)
static int d3d9_tex_lock(LPDIRECT3DTEXTURE9 t, unsigned level, D3DLOCKED_RECT *r, const void *rect, unsigned flags)
{
   (void)t; (void)level; (void)rect; (void)flags;
   locks++; r->pBits=memory; r->Pitch=16; return fail_lock ? -1 : 0;
}
static void d3d9_tex_unlock(LPDIRECT3DTEXTURE9 t, unsigned level, bool wrote)
{ (void)t; (void)level; assert(wrote); unlocks++; }
static int d3d9_tex_create(LPDIRECT3DDEVICE9 dev, unsigned w, unsigned h,
      unsigned levels, unsigned usage, unsigned format, LPDIRECT3DTEXTURE9 *out)
{ (void)dev; (void)w; (void)h; (void)levels; (void)usage; (void)format; tex.refs++; *out=&tex; return 0; }
static void release(LPDIRECT3DTEXTURE9 t) { assert(t->refs); t->refs--; }
#define IDirect3DTexture9_Release release
#define IDirect3DSurface9_Release release
static int acquire(LPDIRECT3DSURFACE9 *out, LPDIRECT3DSURFACE9 t) { t->refs++; *out=t; return 0; }
#define IDirect3DDevice9_GetBackBuffer(d,a,b,c,out) acquire(out,&back_surface)
static unsigned creates;
#ifndef INLINE
#define INLINE
#endif
#define IDirect3DDevice9_CreateOffscreenPlainSurface(d,w,h,f,p,out,s) ((void)(f), creates++, acquire(out,&read_surface))
/* The device's turn (gfx/common/d3d9_hw.h): given back as often as taken */
static unsigned turns;
static void d3d9_device_begin(d3d9_video_t *d3d) { (void)d3d; turns++; }
static void d3d9_device_end(d3d9_video_t *d3d)
{ (void)d3d; assert(turns); turns--; }
static bool d3d9_hlsl_device_get_render_target_data(LPDIRECT3DDEVICE9 d, LPDIRECT3DSURFACE9 a, LPDIRECT3DSURFACE9 b)
{ (void)d; (void)a; (void)b; return true; }
#define IDirect3DSurface9_LockRect(t,r,rect,flags) d3d9_tex_lock(t,0,r,rect,flags)
#define IDirect3DSurface9_UnlockRect(t) (++unlocks)
#include "pass_vbuf.inc"
static void render(struct shader_pass *pass, unsigned width, unsigned height)
{
#include "vertex.inc"
   draws++;
}
static void upload_menu(d3d9_video_t *d3d, unsigned dims, bool rgb32, float alpha, const void *frame)
{
   D3DLOCKED_RECT d3dlr;
#include "menu.inc"
}
#include "texture.inc"
/* A screenshot asks for its frame again; the frame takes the copy where
 * @redraw_copies, as d3d9_read_dest_take() does before Present. */
static d3d9_video_t *redraw_drv;
static unsigned redraws, redraw_copies, resize;
static void video_driver_cached_frame(void)
{
   redraws++;
   if (resize)
      redraw_drv->out_vp.Width++;
   assert(redraw_drv->read_dest);
   if (redraw_copies)
      redraw_drv->read_dest=NULL;
}
/* The recording's ring stands aside: its fallback is what is tested */
static bool d3d9_record_read(d3d9_video_t *d3d, uint8_t *buffer, bool bgrx, bool *ret)
{ (void)d3d; (void)buffer; (void)bgrx; (void)ret; return false; }
#include "readback.inc"
/* D3D8's 16-bit surfaces share the same locked-row converter.
 * Compare both output formats to bit replication, including SIMD tails. */
static void check_rgb565(void)
{
   uint16_t src[2][36];
   uint32_t dest[2 * 33 + 1];
   uint8_t *bytes = (uint8_t*)dest;
   unsigned base, i, bpp;
   for (base = 0; base < 65536; base += 66)
   {
      for (i = 0; i < 66; i++)
         src[i / 33][i % 33 + 1] = (uint16_t)(base + i);
      for (bpp = 3; bpp <= 4; bpp++)
      {
         memset(dest, 0xa5, sizeof(dest));
         assert(d3d_read_locked_pixels(bytes, src, sizeof(src[0]),
                  34, 2, 1, 0, 33, 2, false, bpp == 4));
         assert(bytes[66 * bpp] == 0xa5);
         for (i = 0; i < 66; i++)
         {
            unsigned p = (uint16_t)(base + i);
            unsigned r = p >> 11, g = (p >> 5) & 63, b = p & 31;
            unsigned row = bpp == 4 ? i / 33 : 1 - i / 33;
            const uint8_t *px = bytes + (row * 33 + i % 33) * bpp;
            assert(px[0] == ((b << 3) | (b >> 2)));
            assert(px[1] == ((g << 2) | (g >> 4)));
            assert(px[2] == ((r << 3) | (r >> 2)));
         }
      }
   }
}

int main(void)
{
   struct shader_pass pass;
   d3d9_video_t drv;
   struct menu menu;
   uint32_t pixels[4]={0xff102030,0xff405060,0xff708090,0xffa0b0c0};
   uint16_t pixels16[4]={0xf123,0xf456,0xf789,0xfabc};
   struct texture_image image={2,2,pixels};
   struct d3d9_texture_info info;
   uintptr_t id=0;
   bool bottom_up=true;
   uint8_t out[17], saved[sizeof(memory)];
   unsigned mode;
   check_rgb565();
   memset(&pass,0,sizeof(pass)); pass.info.tex_dims=VIDEO_SCALE_PACK(4,4);
   memset(&drv,0,sizeof(drv)); drv.dev=&drv; drv.menu=&menu;
   menu.tex=&tex; tex.refs=1;
   drv.vp.full_dims=VIDEO_SCALE_PACK(2,2); drv.out_vp.Width=drv.out_vp.Height=2;
   info.type=0; info.userdata=&drv; info.data=&image;
   fail_lock=1;
   render(&pass,2,2);
   assert(locks==1 && unlocks==0 && draws==0 && pass.last_dims==0);
   fail_lock=0; render(&pass,2,2);
   assert(locks==2 && unlocks==1 && draws==1 && pass.last_dims==VIDEO_SCALE_PACK(2,2));
   render(&pass,2,2); assert(locks==2 && draws==2);
   for(mode=0;mode<2;mode++)
   {
      memset(memory,0xa5,sizeof(memory)); memcpy(saved,memory,sizeof(saved));
      locks=unlocks=0; fail_lock=1;
      upload_menu(&drv,VIDEO_SCALE_PACK(2,2),mode!=0,1.0f,mode ? (void*)pixels : (void*)pixels16);
      assert(locks==1 && unlocks==0 && memcmp(memory,saved,sizeof(saved))==0);
      fail_lock=0;
      upload_menu(&drv,VIDEO_SCALE_PACK(2,2),mode!=0,1.0f,mode ? (void*)pixels : (void*)pixels16);
      assert(locks==2 && unlocks==1);
      assert(memcmp(memory,mode ? (void*)pixels : (void*)pixels16,mode ? 8 : 4)==0);
   }
   locks=unlocks=0; fail_lock=1;
   d3d9_hlsl_video_texture_load_d3d(&info,&id);
   assert(locks==1 && unlocks==0 && id==0 && tex.refs==1);
   fail_lock=0; d3d9_hlsl_video_texture_load_d3d(&info,&id);
   assert(locks==2 && unlocks==1 && id==(uintptr_t)&tex && tex.refs==2);
   release((LPDIRECT3DTEXTURE9)id);
   memset(out,0xa5,sizeof(out)); locks=unlocks=0; fail_lock=1;
   redraw_drv=&drv;
   assert(!d3d9_hlsl_read_viewport(&drv,out,false));
   for(mode=0;mode<sizeof(out);mode++) assert(out[mode]==0xa5);
   assert(locks==1 && unlocks==0 && back_surface.refs==0 && read_surface.refs==0);
   fail_lock=0; assert(d3d9_hlsl_read_viewport(&drv,out,false));
   assert(locks==2 && unlocks==1 && back_surface.refs==0 && read_surface.refs==0);
   assert(out[0]==0x90 && out[1]==0x80 && out[2]==0x70);
   /* both redrew, and neither got its copy: the back buffer was read */
   assert(redraws==2 && !drv.read_dest);
   redraw_copies=1; assert(d3d9_hlsl_read_viewport(&drv,out,false));
   assert(redraws==3 && !drv.read_dest && back_surface.refs==0);
   assert(d3d9_hlsl_read_viewport(&drv,out,true) && redraws==3);
   drv.read_recording=true; assert(d3d9_hlsl_read_viewport(&drv,out,false));
   assert(redraws==3 && !drv.read_dest && read_surface.refs==1);
   mode=creates;
   assert(d3d9_hlsl_read_viewport(&drv,out,false) && creates==mode);
   memset(out,0xa5,sizeof(out));
   assert(d3d9_hlsl_read_viewport_bgrx(&drv,out,false,&bottom_up));
   assert(!bottom_up && creates==mode && out[16]==0xa5);
   assert(!memcmp(out,pixels,16));
   drv.out_vp.X=1;
   assert(d3d9_hlsl_read_viewport_bgrx(&drv,out,false,&bottom_up));
   assert(!memcmp(out,pixels+1,4) && !memcmp(out+8,pixels+3,4));
   for(mode=4;mode<8;mode++) assert(!out[mode] && !out[mode+8]);
   drv.out_vp.X=0;
   mode=creates;
   drv.vp.full_dims=VIDEO_SCALE_PACK(3,2);
   assert(d3d9_hlsl_read_viewport(&drv,out,false) && creates==mode+1);
   assert(read_surface.refs==1);
   d3d9_read_surface_free(&drv);
   d3d9_read_surface_free(&drv);
   assert(read_surface.refs==0);
   drv.read_recording=false;resize=1;
   mode=locks;
   assert(!d3d9_hlsl_read_viewport(&drv,out,false));
   assert(locks==mode && !drv.read_dest && !read_surface.refs);
   release(menu.tex); assert(tex.refs==0);
   puts("D3D9 failed locks: vertex retry, 16/32-bit menu, texture cleanup and readback PASS");
   assert(!turns);
   return 0;
}
