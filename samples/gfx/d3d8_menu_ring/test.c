/* The Direct3D 8 driver's menu vertices, by d3d8_menu_vertices_lock() cut
 * from gfx/drivers/d3d8.c: no draw is refused for want of room, none
 * writes over what the GPU may still read, and no lock is one that waits
 * for it. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

typedef unsigned long DWORD;
typedef unsigned char BYTE;
typedef long HRESULT;
#define FAILED(hr) ((hr) < 0)
#define D3DUSAGE_WRITEONLY  0x0008
#define D3DUSAGE_DYNAMIC    0x0200
#define D3DLOCK_NOSYSLOCK   0x0800
#define D3DLOCK_NOOVERWRITE 0x1000
#define D3DLOCK_DISCARD     0x2000
typedef struct { float x, y, z; uint32_t color; float u, v; } Vertex;
typedef struct { int unused; } *LPDIRECT3DVERTEXBUFFER8;

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); fails++; } } while (0)
static int fails, fail_lock;
static unsigned locks, discards;
static BYTE *memory;
static unsigned char *used; /* bytes of it a draw reads */
static unsigned memory_size;

static HRESULT IDirect3DVertexBuffer8_Lock(LPDIRECT3DVERTEXBUFFER8 b,
      unsigned offset, unsigned size, BYTE **out, DWORD flags)
{
   unsigned i;
   (void)b;
   if (fail_lock)
      return -1;
   locks++;
   /* Neither is a lock the driver has to wait in */
   CHECK(((flags & D3DLOCK_DISCARD) != 0) != ((flags & D3DLOCK_NOOVERWRITE) != 0));
   if (flags & D3DLOCK_DISCARD)
   {
      /* other memory, which nothing reads yet */
      memset(used, 0, memory_size);
      discards++;
   }
   CHECK(size && offset + size <= memory_size);
   for (i = 0; i < size; i++)
      if (used[offset + i])
         break;
   CHECK(i == size);
   memset(used + offset, 1, size);
   *out = memory + offset;
   return 0;
}

#include "ring.inc"

int main(void)
{
   int handle;
   int offset = 0;
   unsigned i, n, start = 0, sum = 0;
   LPDIRECT3DVERTEXBUFFER8 vbo = (LPDIRECT3DVERTEXBUFFER8)&handle;

   memory_size = D3D8_MENU_VERTICES * sizeof(Vertex);
   memory      = (BYTE*)malloc(memory_size);
   used        = (unsigned char*)calloc(memory_size, 1);
   if (!memory || !used)
      return 1;
   CHECK(D3D8_MENU_VBO_USAGE & D3DUSAGE_DYNAMIC);

   for (i = 0; i < 20000; i++)
   {
      Vertex *v;
      n = 4 + (i * 7) % 90;
      v = d3d8_menu_vertices_lock(vbo, D3D8_MENU_VERTICES, &offset, n, &start);
      CHECK(v == (Vertex*)memory + start);
      CHECK(offset == (int)(start + n) && offset <= D3D8_MENU_VERTICES);
      sum += n;
   }
   CHECK(locks == 20000);
   CHECK(discards >= sum / D3D8_MENU_VERTICES
         && discards <= sum / (D3D8_MENU_VERTICES - 94) + 1);

   /* As many as it holds; more is refused and moves nothing */
   CHECK(d3d8_menu_vertices_lock(vbo, D3D8_MENU_VERTICES, &offset,
            D3D8_MENU_VERTICES, &start) && !start);
   n = (unsigned)offset;
   CHECK(!d3d8_menu_vertices_lock(vbo, D3D8_MENU_VERTICES, &offset,
            D3D8_MENU_VERTICES + 1, &start) && offset == (int)n);
   CHECK(!d3d8_menu_vertices_lock(vbo, D3D8_MENU_VERTICES, &offset, 0, &start));
   CHECK(!d3d8_menu_vertices_lock(NULL, D3D8_MENU_VERTICES, &offset, 4, &start));

   /* A lost device's lock, tried where the ring wraps: the next one is
    * at the start still, and still asks for other memory */
   fail_lock = 1;
   CHECK(!d3d8_menu_vertices_lock(vbo, D3D8_MENU_VERTICES, &offset, 4, &start));
   fail_lock = 0;
   n = discards;
   CHECK(d3d8_menu_vertices_lock(vbo, D3D8_MENU_VERTICES, &offset, 4, &start)
         && !start && discards == n + 1);

   free(memory);
   free(used);
   puts(fails ? "d3d8 menu ring: FAILED" : "d3d8 menu ring: PASS");
   return fails != 0;
}
