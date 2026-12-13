/* Exercise the shipping allocation/map/fence decisions, without a GPU SDK. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "../../../gfx/gfx_display.h"
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#ifndef NO_MOCK_HDR
#define HAVE_DXGI_HDR 1
#endif
#define HAVE_GL_SYNC 1
#define GL2_HW_RING_SYNC 1
#define GL_MAP_WRITE_BIT 1
#define GL_MAP_UNSYNCHRONIZED_BIT 4
#define GL_ARRAY_BUFFER 1
#define GL_STREAM_DRAW 1
#define GL_ALREADY_SIGNALED 10
#define GL_CONDITION_SATISFIED 11
#define GL_TIMEOUT_EXPIRED 12
#define GL_SYNC_GPU_COMMANDS_COMPLETE 13
#define FAILED(a) ((a) < 0)
typedef unsigned GLuint;
typedef unsigned GLenum;
typedef size_t GLsizeiptr;
typedef struct mock_sync { bool ready; } *GLsync;
typedef struct
{
   struct { GLuint vbo; GLsync fence; unsigned capacity; bool busy; } mesh_stream[3];
   int version_major, version_minor;
} gl2_t;
typedef gl2_t gl3_t;
static unsigned count = 3, writes, allocations, maps, releases;
static bool fail_allocate, fail_map, fail_unmap;
static void *stores[64];
static unsigned stores_count, bound;
static void *current;
static void gen_buffers(unsigned n, GLuint *id) { assert(n == 1 && stores_count < 64); *id = ++stores_count; }
#define glGenBuffers gen_buffers
static void bind_buffer(unsigned target, GLuint id) { (void)target; bound = id; current = id ? stores[id - 1] : NULL; }
#define glBindBuffer bind_buffer
static void delete_buffers(unsigned n, GLuint *id) { assert(n == 1 && *id); }
#define glDeleteBuffers delete_buffers
static void buffer_data(unsigned target, size_t bytes, void *data, unsigned usage)
{
   (void)target; (void)usage; assert(!data && bound && !stores[bound - 1]); allocations++;
   current = malloc(bytes); assert(current);
   stores[bound - 1] = current;
}
#define glBufferData buffer_data
static void *map_range(unsigned target, size_t offset, size_t bytes, unsigned flags)
{
   (void)target; (void)bytes; assert(!offset && flags == 5); maps++;
   return fail_map ? NULL : current;
}
static bool unmap(unsigned target) { (void)target; return !fail_unmap; }
static GLsync make_sync(unsigned condition, unsigned flags)
{ GLsync sync = (GLsync)calloc(1, sizeof(*sync)); assert(condition == 13 && !flags && sync); return sync; }
static unsigned sync_status(GLsync sync, unsigned flags, uint64_t timeout)
{ assert(!flags && !timeout); return sync->ready ? GL_ALREADY_SIGNALED : GL_TIMEOUT_EXPIRED; }
static void delete_sync(GLsync sync) { free(sync); }
static void *(*glMapBufferRange)(unsigned, size_t, size_t, unsigned) = map_range;
static bool (*glUnmapBuffer)(unsigned) = unmap;
static GLsync (*glFenceSync)(unsigned, unsigned) = make_sync;
static unsigned (*glClientWaitSync)(GLsync, unsigned, uint64_t) = sync_status;
static void (*glDeleteSync)(GLsync) = delete_sync;
/* D3D12 resources are never released or overwritten while a queued reader
 * still owns their fence. The mock keeps the same mapped address until free. */
typedef uint64_t UINT64;
typedef UINT64 D3D12_GPU_VIRTUAL_ADDRESS;
typedef struct { size_t Begin, End; } D3D12_RANGE;
typedef struct { UINT64 BufferLocation; unsigned SizeInBytes, StrideInBytes; } D3D12_VERTEX_BUFFER_VIEW;
typedef struct resource { void *bytes; } *D3D12Resource;
struct fence;
struct fence_vtable { UINT64 (*GetCompletedValue)(struct fence *); };
struct fence { struct fence_vtable *lpVtbl; UINT64 completed; };
static UINT64 completed(struct fence *f) { return f->completed; }
static struct fence_vtable fence_vtable = { completed };
typedef uintptr_t D3D12PipelineState;
enum { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
   DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
   D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST };
typedef struct
{
   D3D12Resource pResource;
   unsigned Type;
   struct { UINT64 Offset; struct { unsigned Format, Width, Height, Depth, RowPitch; } Footprint; } PlacedFootprint;
} D3D12_TEXTURE_COPY_LOCATION;
struct command;
struct command_vtable { void (*CopyTextureRegion)(struct command*, const D3D12_TEXTURE_COPY_LOCATION*, unsigned, unsigned, unsigned, const D3D12_TEXTURE_COPY_LOCATION*, void*); };
struct command { struct command_vtable *lpVtbl; unsigned copies; UINT64 offset; };
static void copy_row(struct command *cmd, const D3D12_TEXTURE_COPY_LOCATION *dst,
      unsigned x, unsigned y, unsigned z, const D3D12_TEXTURE_COPY_LOCATION *src, void *box)
{
   assert(dst->pResource && !x && y < 256 && !z && !box);
   assert(src->PlacedFootprint.Offset % 512 == 0 && src->PlacedFootprint.Footprint.RowPitch == 2048);
   assert(src->PlacedFootprint.Footprint.Width == 484 && src->PlacedFootprint.Footprint.Height == 1);
   cmd->copies++; cmd->offset = src->PlacedFootprint.Offset;
}
static struct command_vtable command_vtable = {copy_row};
typedef struct { struct { unsigned Width, Height, Format; } desc; bool dirty; D3D12Resource handle; } d3d12_texture_t;
#define D3D12_MESH_CB_SIZE 256
#define D3D12_MESH_CB_SLOTS 256
#define D3D12_RESOURCE_TRANSITION(cmd, tex, before, after) do { assert((cmd) && (tex) && (before) != (after)); } while (0)
typedef struct
{
   struct { struct fence *fence; UINT64 fenceValue; struct command *cmd; } queue;
   struct { unsigned current_rt_format; } chain;
   D3D12PipelineState music_pipe;
#ifdef HAVE_DXGI_HDR
   D3D12PipelineState music_pipe_hdr, music_pipe_f16;
#endif
   uint8_t *mesh_cb_mapped;
   D3D12Resource mesh_cb;
   UINT64 mesh_cb_fence[D3D12_MESH_CB_SLOTS];
   unsigned mesh_cb_next;
   void *device;
   unsigned cpu_write_heap;
   struct
   {
      D3D12Resource buffer;
      gfx_display_mesh_vertex_t *mapped;
      D3D12_VERTEX_BUFFER_VIEW view;
      UINT64 fence;
      unsigned capacity;
   } mesh_stream[3];
} d3d12_video_t;
static UINT64 d3d12_create_buffer(void *device, unsigned heap, UINT64 bytes, D3D12Resource *out)
{
   (void)device; (void)heap; allocations++;
   if (fail_allocate) return 0;
   *out = (D3D12Resource)malloc(sizeof(**out)); assert(*out);
   (*out)->bytes = malloc((size_t)bytes); assert((*out)->bytes);
   return 123;
}
static int D3D12Map(D3D12Resource r, unsigned sub, D3D12_RANGE *range, void **out)
{
   assert(!sub && !range->Begin && !range->End); maps++;
   if (fail_map) return -1;
   *out = r->bytes;
   return 0;
}
static void release_resource(D3D12Resource r)
{
   if (r) { free(r->bytes); free(r); releases++; }
}
#define Release(r) release_resource(r)
static void d3d12_upload_texture(struct command *cmd, d3d12_texture_t *texture, d3d12_video_t *video)
{ assert(cmd == video->queue.cmd && texture->dirty); texture->dirty = false; }
#include "mesh_stream_sim.h"
static void music_hdr_upload(void)
{
   d3d12_video_t *video = (d3d12_video_t*)calloc(1, sizeof(*video));
   d3d12_texture_t texture;
   struct resource arena, image;
   struct command cmd;
   struct fence fence;
   uint8_t row[1936];
   unsigned format, i, copies;
   assert(video); memset(&texture, 0, sizeof(texture)); memset(&cmd, 0, sizeof(cmd));
   arena.bytes = calloc(D3D12_MESH_CB_SLOTS, D3D12_MESH_CB_SIZE); assert(arena.bytes);
   video->mesh_cb_mapped = (uint8_t*)arena.bytes; video->mesh_cb = &arena;
   fence.lpVtbl = &fence_vtable; fence.completed = 0;
   cmd.lpVtbl = &command_vtable; video->queue.cmd = &cmd;
   video->queue.fence = &fence; video->queue.fenceValue = 7; video->music_pipe = 1;
#ifdef HAVE_DXGI_HDR
   video->music_pipe_hdr = 2; video->music_pipe_f16 = 3;
#endif
   texture.desc.Width = 484; texture.desc.Height = 256;
   texture.desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; texture.handle = &image; texture.dirty = true;
   memset(row, 0x37, sizeof(row));
   for (format = DXGI_FORMAT_R8G8B8A8_UNORM; format <= DXGI_FORMAT_R16G16B16A16_FLOAT; format++)
   {
      video->chain.current_rt_format = format;
#ifdef HAVE_DXGI_HDR
      assert(d3d12_music_pipeline(video) == (format == DXGI_FORMAT_R10G10B10A2_UNORM ? 2u
            : format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 3u : 1u));
#endif
      assert(gfx_display_d3d12_music_upload(video, (uintptr_t)&texture, 255, row) == VIDEO_TEXTURE_UPDATE_DONE);
      assert(!memcmp(video->mesh_cb_mapped + cmd.offset, row, sizeof(row)));
   }
   assert(!texture.dirty);
   copies = cmd.copies;
   memset(row, 0x59, sizeof(row));
   for (i = 0; i < D3D12_MESH_CB_SLOTS; i++) video->mesh_cb_fence[i] = 8;
   assert(gfx_display_d3d12_music_upload(video, (uintptr_t)&texture, 0, row) == VIDEO_TEXTURE_UPDATE_DROPPED);
   assert(cmd.copies == copies && ((uint8_t*)arena.bytes)[0] == 0x37);
   fence.completed = 8;
   assert(gfx_display_d3d12_music_upload(video, (uintptr_t)&texture, 0, row) == VIDEO_TEXTURE_UPDATE_DONE);
   assert(!memcmp(video->mesh_cb_mapped + cmd.offset, row, sizeof(row)));
#ifdef HAVE_DXGI_HDR
   video->music_pipe_hdr = video->music_pipe_f16 = 0;
   assert(gfx_display_d3d12_music_upload(video, (uintptr_t)&texture, 0, row) == VIDEO_TEXTURE_UPDATE_REFUSED);
#endif
   assert(gfx_display_d3d12_music_upload(video, (uintptr_t)&texture, 256, row) == VIDEO_TEXTURE_UPDATE_REFUSED);
   free(arena.bytes); free(video);
   puts("PASS: shipping D3D12 SDR/HDR10/FP16 selection and fenced spectrum uploads");
}
static unsigned write_vertices(void *user, gfx_display_mesh_vertex_t *out)
{
   unsigned i;
   assert(user == &writes); writes++;
   for (i = 0; i < count; i++) { memset(&out[i], 0, sizeof(out[i])); out[i].x = (float)writes; }
   return count;
}
int main(void)
{
   gfx_display_mesh_t mesh;
   gfx_display_mesh_stream_t stream;
   gfx_display_mesh_vertex_t *old;
   gl2_t gl;
   static d3d12_video_t d3d;
   struct fence fence;
   unsigned before, i;
   music_hdr_upload();
   memset(&mesh, 0, sizeof(mesh)); memset(&gl, 0, sizeof(gl)); memset(&d3d, 0, sizeof(d3d));
   stream.write = write_vertices; stream.user = &writes; stream.vertex_count = 3;
   mesh.vertices = (gfx_display_mesh_vertex_t*)&stream; mesh.vertex_count = 3;
   gl.version_major = 4;
   assert(gl2_mesh_stream_fill(&gl, &mesh) == 0);
   old = (gfx_display_mesh_vertex_t*)stores[gl.mesh_stream[0].vbo - 1];
   gl.mesh_stream[0].busy = true; gl.mesh_stream[0].fence = glFenceSync(13, 0);
   assert(gl3_mesh_stream_fill(&gl, &mesh) == 1 && old[0].x == 1.0f);
   gl.mesh_stream[1].busy = true; gl.mesh_stream[1].fence = glFenceSync(13, 0);
   assert(gl3_mesh_stream_fill(&gl, &mesh) == 2);
   gl.mesh_stream[2].busy = true; gl.mesh_stream[2].fence = glFenceSync(13, 0);
   before = writes; assert(gl3_mesh_stream_fill(&gl, &mesh) == -1 && writes == before);
   gl.mesh_stream[0].fence->ready = true; before = allocations;
   assert(gl3_mesh_stream_fill(&gl, &mesh) == 0 && allocations == before);
   gl.mesh_stream[0].busy = true; before = writes;
   assert(gl3_mesh_stream_fill(&gl, &mesh) == -1 && writes == before);
   gl.mesh_stream[0].busy = false;
   fail_map = true; before = writes; assert(gl3_mesh_stream_fill(&gl, &mesh) == -1 && writes == before);
   fail_map = false; fail_unmap = true; assert(gl2_mesh_stream_fill(&gl, &mesh) == -1); fail_unmap = false;
   before = allocations; gl.version_major = 2;
   assert(gl2_mesh_stream_fill(&gl, &mesh) == -1 && allocations == before);
   glMapBufferRange = NULL; assert(gl3_mesh_stream_fill(&gl, &mesh) == -1); glMapBufferRange = map_range;
   glUnmapBuffer = NULL; assert(gl3_mesh_stream_fill(&gl, &mesh) == -1); glUnmapBuffer = unmap;
   fence.lpVtbl = &fence_vtable; fence.completed = 0; d3d.queue.fence = &fence;
   for (i = 0; i < 3; i++) assert(d3d12_mesh_stream_fill(&d3d, &mesh) == (int)i);
   old = d3d.mesh_stream[0].mapped; before = writes;
   assert(d3d12_mesh_stream_fill(&d3d, &mesh) == -1 && writes == before);
   assert(old[0].x == (float)(writes - 2));
   fence.completed = 1; d3d.queue.fenceValue = 1; before = allocations;
   assert(d3d12_mesh_stream_fill(&d3d, &mesh) == 0 && allocations == before);
   /* Grow a completed slot; failed allocation or mapping must keep its old store. */
   fence.completed = 2; d3d.queue.fenceValue = 2;
   mesh.vertex_count = stream.vertex_count = count = 6000;
   fail_allocate = true; before = writes;
   assert(d3d12_mesh_stream_fill(&d3d, &mesh) == -1 && writes == before && d3d.mesh_stream[0].mapped == old);
   fail_allocate = false; fail_map = true;
   assert(d3d12_mesh_stream_fill(&d3d, &mesh) == -1 && writes == before && d3d.mesh_stream[0].mapped == old);
   fail_map = false; assert(d3d12_mesh_stream_fill(&d3d, &mesh) == 0 && d3d.mesh_stream[0].capacity == 8192);
   mesh.vertex_count = GFX_DISPLAY_MESH_STREAM_MAX_VERTICES + 1; before = allocations;
   assert(d3d12_mesh_stream_fill(&d3d, &mesh) == -1 && allocations == before);
   for (i = 0; i < 3; i++) release_resource(d3d.mesh_stream[i].buffer);
   for (i = 0; i < 3; i++) if (gl.mesh_stream[i].fence) glDeleteSync(gl.mesh_stream[i].fence);
   for (i = 0; i < stores_count; i++) free(stores[i]);
   puts("PASS: native GL/D3D12 completed-fence lends, bounded reuse, failure and growth");
   return 0;
}
