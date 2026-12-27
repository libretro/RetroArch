#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#define VIDEO_SCALE_PACK(w,h) (((w)<<16)|(h))
#define VIDEO_SCALE_W(v) ((v)>>16)
#define VIDEO_SCALE_H(v) ((v)&65535u)
#define VIDEO_POS_X(v) ((int)((v)>>16))
#define VIDEO_POS_Y(v) ((int)((v)&65535u))
#include <gfx/scaler/pixconv.h>
#include "record_ring.h"
#define DXGI_FORMAT_R8G8B8A8_UNORM_SRGB 3
#define DXGI_FORMAT_B8G8R8A8_UNORM_SRGB 4
typedef unsigned DXGI_FORMAT;
struct video_viewport {unsigned dims,full_dims,pos;};
#define D3D11_ST_FLAG_READBACK_PENDING 1
#define D3D11_MAP_READ 1
#define D3D11_MAP_FLAG_DO_NOT_WAIT 2
#define DXGI_ERROR_WAS_STILL_DRAWING 9
#define FAILED(hr) ((hr)<0)
#define DXGI_FORMAT_R8G8B8A8_UNORM 1
#define DXGI_FORMAT_B8G8R8A8_UNORM 2
#define RARCH_ERR printf

typedef long HRESULT;
typedef struct { unsigned Width,Height,Format; } D3D11_TEXTURE2D_DESC;
typedef struct { void *pData;unsigned RowPitch; } D3D11_MAPPED_SUBRESOURCE;
typedef void *D3D11Resource;
struct texture;
struct texture_methods { void (*GetDesc)(struct texture*,D3D11_TEXTURE2D_DESC*); };
struct texture { struct texture_methods *lpVtbl; bool busy; uint8_t value; };
typedef struct texture *D3D11Texture2D;
struct context;
struct context_methods {
 HRESULT (*Map)(struct context*,D3D11Resource,unsigned,unsigned,unsigned,D3D11_MAPPED_SUBRESOURCE*);
 void (*Unmap)(struct context*,D3D11Resource,unsigned);
};
struct context { struct context_methods *lpVtbl; };
typedef struct {
 struct video_viewport vp;
 struct {record_ring_t ring;bool enable,streaming;D3D11Texture2D staging[RECORD_RING_SLOTS];} record;
 struct {bool active;int lock;} hw_v2;
 unsigned flags;
 struct context *context;
} d3d11_video_t;
static d3d11_video_t state;
static int turns;
static unsigned next_dims,maps,redraws,captures,map_flags;
static HRESULT map_result;
static uint8_t pixels[8*8*4];
static void desc(struct texture *t,D3D11_TEXTURE2D_DESC *d)
{ (void)t;d->Width=VIDEO_SCALE_W(state.vp.dims);d->Height=VIDEO_SCALE_H(state.vp.dims);d->Format=DXGI_FORMAT_B8G8R8A8_UNORM; }
static HRESULT map(struct context *c,D3D11Resource r,unsigned sub,unsigned kind,unsigned flags,D3D11_MAPPED_SUBRESOURCE *m)
{ struct texture *t=(struct texture*)r;(void)c;(void)sub;(void)kind;maps++;map_flags=flags;
 if(t->busy && (flags & D3D11_MAP_FLAG_DO_NOT_WAIT))return DXGI_ERROR_WAS_STILL_DRAWING;
 t->busy=false;if(t->value)memset(pixels,t->value,sizeof(pixels));m->pData=pixels;m->RowPitch=VIDEO_SCALE_W(state.vp.dims)*4;return map_result; }
static void unmap(struct context *c,D3D11Resource r,unsigned sub){(void)c;(void)r;(void)sub;}
static struct texture_methods texture_vtable={desc};
static struct texture textures[RECORD_RING_SLOTS];
static struct context_methods context_vtable={map,unmap};
static struct context context={&context_vtable};
static uint8_t shown;
static bool d3d11_record_capture(d3d11_video_t *s)
{
 int slot=record_ring_slot(&s->record.ring,0,0);
 captures++;assert(slot>=0);s->record.enable=true;
 s->record.staging[slot]=&textures[slot];textures[slot].lpVtbl=&texture_vtable;
 textures[slot].busy=true;textures[slot].value=shown;
 record_ring_shown(&s->record.ring,slot);
 return true;
}
static void d3d11_turns_enter(int *lock) { assert(!(*lock)++);turns++; }
static void d3d11_turns_leave(int *lock) { assert(!--(*lock)); }
/* The GPU is through with the frame @value */
static void finish(unsigned value)
{ unsigned i;for(i=0;i<RECORD_RING_SLOTS;i++)if(textures[i].value==value)textures[i].busy=false; }
static void video_driver_cached_frame(void)
{ redraws++;state.vp.dims=state.vp.full_dims=next_dims;d3d11_record_capture(&state);state.flags&=~D3D11_ST_FLAG_READBACK_PENDING; }
#include "readback.inc"
static void reset(unsigned before,unsigned after)
{ memset(&state,0,sizeof(state));record_ring_reset(&state.record.ring);memset(textures,0,sizeof(textures));shown=0;state.vp.dims=state.vp.full_dims=before;state.context=&context;next_dims=after;maps=redraws=captures=map_flags=0;map_result=0;memset(pixels,0x44,sizeof(pixels)); }
static void resized(unsigned before,unsigned after)
{
 uint8_t destination[8*8*3+16];unsigned i;bool copied;
 reset(before,after);memset(destination,0xa5,sizeof(destination));
 copied=d3d11_gfx_read_viewport(&state,destination,false);
 for(i=0;i<sizeof(destination);i++)assert(destination[i]==0xa5);
 assert(!copied && redraws==1 && maps==0 && !(state.flags&D3D11_ST_FLAG_READBACK_PENDING));
 state.record.enable=false;
 assert(d3d11_gfx_read_viewport(&state,destination,true));
}
int main(void)
{
 uint8_t destination[8*8*3+16];unsigned i;
 bool bottom_up=true;
 resized(VIDEO_SCALE_PACK(2,2),VIDEO_SCALE_PACK(4,4));
 resized(VIDEO_SCALE_PACK(4,4),VIDEO_SCALE_PACK(2,2));
 resized(VIDEO_SCALE_PACK(2,4),VIDEO_SCALE_PACK(4,2));
 reset(VIDEO_SCALE_PACK(2,2),VIDEO_SCALE_PACK(2,2));memset(destination,0xa5,sizeof(destination));
 assert(d3d11_gfx_read_viewport(&state,destination,false));
 for(i=0;i<12;i++)assert(destination[i]==0x44);
 for(;i<sizeof(destination);i++)assert(destination[i]==0xa5);
 assert(redraws==1 && maps==1 && map_flags==0);
 reset(VIDEO_SCALE_PACK(2,2),VIDEO_SCALE_PACK(2,2));
 state.record.streaming=true;shown=1;d3d11_record_capture(&state);
 assert(!d3d11_gfx_read_viewport(&state,destination,false));
 assert(redraws==0 && maps==1 && map_flags==D3D11_MAP_FLAG_DO_NOT_WAIT);
 finish(1);
 /* No frame shown since: the last one again */
 assert(d3d11_gfx_read_viewport_bgrx(&state,destination,false,&bottom_up));
 assert(!bottom_up && destination[0]==1 && destination[15]==1 && destination[16]!=1);
 assert(d3d11_gfx_read_viewport(&state,destination,false) && destination[0]==1);
 /* Every frame once and in turn, three frames late */
 reset(VIDEO_SCALE_PACK(2,2),VIDEO_SCALE_PACK(2,2));state.record.streaming=true;
 for(i=1;i<=100;i++)
 {
  shown=(uint8_t)i;d3d11_record_capture(&state);
  if(i>3)finish(i-3);
  if(i<=3)assert(!d3d11_gfx_read_viewport(&state,destination,false));
  else assert(d3d11_gfx_read_viewport(&state,destination,false) && destination[0]==i-3);
 }
 assert(map_flags==D3D11_MAP_FLAG_DO_NOT_WAIT && !redraws);
 /* A GPU that never catches up is waited for, and no frame is lost */
 reset(VIDEO_SCALE_PACK(2,2),VIDEO_SCALE_PACK(2,2));state.record.streaming=true;
 for(i=1;i<=100;i++)
 {
  shown=(uint8_t)i;d3d11_record_capture(&state);
  if(i<RECORD_RING_FULL)assert(!d3d11_gfx_read_viewport(&state,destination,false));
  else assert(d3d11_gfx_read_viewport(&state,destination,false)
    && destination[0]==i-RECORD_RING_FULL+1 && !map_flags);
 }
 /* The threaded wrapper: the newest that is there, never waited for */
 reset(VIDEO_SCALE_PACK(2,2),VIDEO_SCALE_PACK(2,2));state.hw_v2.active=true;
 assert(!d3d11_record_read(&state,destination,true,&bottom_up) && !turns);
 state.record.streaming=true;
 for(i=1;i<=3;i++)
 {
  shown=(uint8_t)i;d3d11_record_capture(&state);
  assert(!d3d11_record_read(&state,destination,true,&bottom_up));
 }
 finish(1);finish(2);
 assert(d3d11_record_read(&state,destination,true,&bottom_up) && destination[0]==2);
 assert(state.record.ring.behind==1);
 assert(!d3d11_record_read(&state,destination,true,&bottom_up));
 finish(3);
 assert(d3d11_record_read(&state,destination,false,&bottom_up) && destination[0]==3 && bottom_up);
 assert(!state.record.ring.behind && turns==6 && !state.hw_v2.lock);
 /* A map that fails gives no frame, and the next is read after it */
 reset(VIDEO_SCALE_PACK(2,2),VIDEO_SCALE_PACK(2,2));state.record.streaming=true;
 shown=1;d3d11_record_capture(&state);finish(1);map_result=-1;
 assert(!d3d11_gfx_read_viewport(&state,destination,false) && !state.record.ring.behind);
 assert(!d3d11_gfx_read_viewport(NULL,destination,false));
 puts("D3D11 resized readback: passed");return 0;
}
