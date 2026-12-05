/* Exercise the shipping allocation/map/fence decisions, without a GPU SDK. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "../../../gfx/gfx_display.h"
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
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
typedef struct
{
   struct { struct fence *fence; UINT64 fenceValue; } queue;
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
#include "mesh_stream_sim.h"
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
   d3d12_video_t d3d;
   struct fence fence;
   unsigned before, i;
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
