/* gl_vertex_ring_put(), cut from gfx/common/gl_common.c, against a GPU
 * some frames behind: nothing it has yet to read is written over, no
 * fence is waited for, and where the ring has no room, or the driver no
 * such buffers, the draw is told to bring its own. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>

typedef unsigned GLenum, GLuint, GLbitfield;
typedef struct fence { unsigned draws; } *GLsync;
#define GL_ARRAY_BUFFER               0x8892
#define GL_MAP_WRITE_BIT              0x0002
#define GL_MAP_PERSISTENT_BIT         0x0040
#define GL_MAP_COHERENT_BIT           0x0080
#define GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117
#define GL_ALREADY_SIGNALED           0x911A
#define GL_TIMEOUT_EXPIRED            0x911B
#define GL_CONDITION_SATISFIED        0x911C

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); fails++; } } while (0)
static int fails;
static int supported = 1, map_fails, fence_fails;
static uint8_t *memory;
static size_t memory_size;
static unsigned *reader;   /* the draw that last reads each 8 bytes */
static unsigned draws, drawn, fences, buffers, bound;

static bool gl_buffer_storage_supported(void) { return supported != 0; }
static void glGenBuffers(int n, GLuint *b) { (void)n; *b = ++buffers + 40; }
static void glDeleteBuffers(int n, const GLuint *b)
{
   (void)n; (void)b;
   buffers--;
   free(memory); free(reader);
   memory = NULL; reader = NULL;
}
static void glBindBuffer(GLenum t, GLuint b) { (void)t; bound = b; }
static void gl_buffer_storage(GLenum t, long size, const void *d, GLbitfield f)
{
   (void)t; (void)d;
   CHECK(f == (GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT));
   memory_size = (size_t)size;
   memory      = (uint8_t*)malloc(memory_size);
   reader      = (unsigned*)calloc(memory_size / 8, sizeof(*reader));
}
static void *glMapBufferRange(GLenum t, long at, long len, GLbitfield f)
{ (void)t; (void)at; (void)len; (void)f; return map_fails ? NULL : memory; }
static GLsync glFenceSync(GLenum c, GLbitfield f)
{
   GLsync s;
   (void)c; (void)f;
   if (fence_fails || !(s = (GLsync)malloc(sizeof(*s))))
      return NULL;
   s->draws = draws;
   fences++;
   return s;
}
static void glDeleteSync(GLsync s) { free(s); fences--; }
static GLenum glClientWaitSync(GLsync s, GLbitfield f, uint64_t ns)
{
   (void)f;
   CHECK(!ns);
   return s->draws <= drawn ? GL_CONDITION_SATISFIED : GL_TIMEOUT_EXPIRED;
}

#include "ring.inc"

static float data[3][64 * 1024];

/* One draw of @n vertices, the GPU @behind draws behind it */
static bool draw(gl_vertex_ring_t **ring, unsigned n, unsigned behind)
{
   const void *src[3];
   size_t len[3], at[3], i, j;
   bool ok;
   src[0] = data[0]; src[1] = data[1]; src[2] = data[2];
   len[0] = len[1] = n * 8; len[2] = n * 16;
   for (i = 0; i < 3; i++)
      for (j = 0; j < len[i] / sizeof(float); j++)
         data[i][j] = (float)(draws * 3 + i) + (float)j / 65536.0f;
   drawn = draws > behind ? draws - behind : 0;
   bound = 0;
   ok    = gl_vertex_ring_put(ring, src, len, at);
   CHECK(ok ? bound != 0 : bound == 0);
   draws++;
   if (!ok)
      return false;
   for (i = 0; i < 3; i++)
   {
      CHECK(!(at[i] % 8) && at[i] + len[i] <= memory_size);
      CHECK(!memcmp(memory + at[i], src[i], len[i]));
      for (j = at[i] / 8; j < (at[i] + len[i]) / 8; j++)
      {
         /* what a draw yet to run reads was not this one's to write */
         if (reader[j] > drawn)
            break;
         reader[j] = draws;
      }
      CHECK(j == (at[i] + len[i]) / 8);
   }
   return true;
}

int main(void)
{
   gl_vertex_ring_t *ring = NULL;
   unsigned i, refused = 0, most = 128 * 1024 / 32;

   for (i = 0; i < 20000; i++)
      CHECK(draw(&ring, 4 + (i * 37) % 700, 24));
   CHECK(buffers == 1 && fences <= 4);

   /* A GPU that falls behind: draws are refused, none waits, and the
    * small ones after a large one do not slip into a fenced part */
   for (i = 0; i < 20000; i++)
      refused += !draw(&ring, (i % 9) ? 4 : 3000, 400);
   CHECK(refused && refused < 20000);
   /* and it goes on once the GPU has caught up */
   CHECK(draw(&ring, 4, 0) && draw(&ring, most, 0));
   CHECK(!draw(&ring, most + 1, 0) && !draw(&ring, 0, 0));
   CHECK(draw(&ring, 4, 0));

   /* No fence to be had: nothing is written over on a guess */
   fence_fails = 1;
   for (refused = i = 0; i < 2000; i++)
      refused += !draw(&ring, 700, 3);
   fence_fails = 0;
   CHECK(refused);
   for (i = 0; i < 100; i++)
      CHECK(draw(&ring, 700, 3));
   gl_vertex_ring_free(&ring);
   CHECK(!ring && !fences && !buffers);
   gl_vertex_ring_free(&ring);

   map_fails = 1;
   CHECK(!draw(&ring, 4, 0) && !draw(&ring, 4, 0) && buffers == 1);
   gl_vertex_ring_free(&ring);
   CHECK(!buffers);
   map_fails = supported = 0;
   CHECK(!draw(&ring, 4, 0) && !draw(&ring, 4, 0) && !buffers);
   gl_vertex_ring_free(&ring);

   puts(fails ? "gl vertex ring: FAILED" : "gl vertex ring: PASS");
   return fails != 0;
}
