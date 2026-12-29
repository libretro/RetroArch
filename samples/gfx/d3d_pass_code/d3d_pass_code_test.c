/* gfx/common/d3d_pass_code.c: the bytecode of a preset's stages.
 *
 * Several threads that ask for the same source at once get one compile
 * between them, and the same bytes; a source that does not compile fails
 * for all of them. The next preset finds the bytecode in the shader
 * cache and compiles nothing, unless the entry is damaged or was made by
 * another compiler or for another target. Neither is a source in Cg's
 * syntax, or another entry point of one, taken for the other.
 *
 * The compiler and the cache are stand-ins in here. */
#define CINTERFACE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <features/features_cpu.h>
#include <rthreads/rthreads.h>

#include "gfx/common/d3d_pass_code.h"
#include "gfx/common/d3dcompiler_common.h"
#include "gfx/video_shader_parse.h"

static unsigned failures;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
         failures++; \
      } \
   } while (0)

/* --- the compiler ---------------------------------------------------- */

struct fake_blob
{
   ID3DBlob    base;
   SIZE_T      len;
   BYTE        data[256];
};

static retro_atomic_int_t compiles;
static retro_atomic_int_t blobs;
static UINT32             compiler_id = 1;

static ULONG STDMETHODCALLTYPE fake_release(ID3DBlob *b)
{
   retro_atomic_fetch_add_int(&blobs, -1);
   free(b);
   return 0;
}

static LPVOID STDMETHODCALLTYPE fake_pointer(ID3DBlob *b)
{
   return ((struct fake_blob*)b)->data;
}

static SIZE_T STDMETHODCALLTYPE fake_size(ID3DBlob *b)
{
   return ((struct fake_blob*)b)->len;
}

static ID3D10BlobVtbl fake_vtbl;

/* for the CRC */
uint64_t cpu_features_get(void) { return 0; }

UINT32 d3d_compiler_id(void) { return compiler_id; }

/* whether the last compile was told that nobody waits for it */
static int told_dropped;

static bool compile(const char *src, size_t len, LPCSTR entry, bool cg,
      LPCSTR target, D3DBlob *out)
{
   struct fake_blob *b;
   retro_atomic_fetch_add_int(&compiles, 1);
   Sleep(50); /* the others ask meanwhile */
   if (strstr(src, "broken"))
      return false;
   b                          = (struct fake_blob*)calloc(1, sizeof(*b));
   fake_vtbl.Release          = fake_release;
   fake_vtbl.GetBufferPointer = fake_pointer;
   fake_vtbl.GetBufferSize    = fake_size;
   b->base.lpVtbl             = &fake_vtbl;
   b->len                     = 64 + len;
   b->data[0]                 = cg;
   strcpy((char*)b->data + 8, entry);
   memcpy(b->data + 32, target, 6);
   memcpy(b->data + 64, src, len);
   retro_atomic_fetch_add_int(&blobs, 1);
   *out = &b->base;
   return true;
}

bool d3d_compile_for(const char *src, size_t len, LPCSTR name, LPCSTR entry,
      LPCSTR target, D3DBlob *out, retro_atomic_int_t *dropped)
{
   (void)name;
   told_dropped = retro_atomic_load_acquire_int(dropped);
   return !strcmp(entry, "main")
      && compile(src, len, entry, false, target, out);
}

bool d3d_compile_cg(const char *src, size_t len, LPCSTR name, LPCSTR entry,
      LPCSTR target, D3DBlob *out, retro_atomic_int_t *dropped)
{
   (void)name;
   (void)dropped;
   return compile(src, len, entry, true, target, out);
}

/* --- the shader cache ------------------------------------------------ */

static struct
{
   char   key[33];
   BYTE   data[256];
   size_t len;
} stored[16];
static unsigned           num_stored;
static retro_atomic_int_t views;

/* The settings' directory: NULL once they are gone */
static const char *settings_root = "cache";

char *video_shader_cache_root(void)
{
   return settings_root ? strdup(settings_root) : NULL;
}

bool video_shader_cache_map_in(enum video_shader_cache_kind kind,
      const char *root, const char *key, video_shader_cache_view_t *view)
{
   unsigned i;
   CHECK(root && !strcmp(root, "cache"), "read in the directory of the set");
   memset(view, 0, sizeof(*view));
   for (i = 0; i < num_stored; i++)
   {
      if (kind != VIDEO_SHADER_CACHE_DXBC || strcmp(stored[i].key, key))
         continue;
      view->data = stored[i].data;
      view->len  = (int64_t)stored[i].len;
      retro_atomic_fetch_add_int(&views, 1);
      return true;
   }
   return false;
}

void video_shader_cache_unmap(video_shader_cache_view_t *view)
{
   if (view->data)
      retro_atomic_fetch_add_int(&views, -1);
   memset(view, 0, sizeof(*view));
}

bool video_shader_cache_write_in(enum video_shader_cache_kind kind,
      const char *root, const char *key, const void *data, size_t len)
{
   unsigned i;
   CHECK(root && !strcmp(root, "cache"), "stored in the directory of the set");
   for (i = 0; i < num_stored; i++)
      if (!strcmp(stored[i].key, key))
         break;
   if (kind != VIDEO_SHADER_CACHE_DXBC || i == 16)
      return false;
   strcpy(stored[i].key, key);
   memcpy(stored[i].data, data, len);
   stored[i].len = len;
   if (i == num_stored)
      num_stored++;
   return true;
}

/* --------------------------------------------------------------------- */

#define THREADS 6

struct asker
{
   d3d_pass_codes_t *codes;
   const char       *src;
   d3d_pass_code_t   code;
   bool              ok;
};

static void ask(void *data)
{
   struct asker *a = (struct asker*)data;
   a->ok           = d3d_pass_code_get(a->codes, a->src, "pass", "ps_5_0",
         &a->code);
}

/* THREADS askers of @src at once; whether every one got the same */
static bool ask_together(d3d_pass_codes_t *codes, const char *src,
      struct asker *a)
{
   sthread_t *t[THREADS];
   bool same = true;
   int i;
   for (i = 0; i < THREADS; i++)
   {
      a[i].codes = codes;
      a[i].src   = src;
      t[i]       = sthread_create(ask, &a[i]);
   }
   for (i = 0; i < THREADS; i++)
      sthread_join(t[i]);
   for (i = 1; i < THREADS; i++)
      if (     a[i].ok != a[0].ok || a[i].code.data != a[0].code.data
            || a[i].code.len != a[0].code.len)
         same = false;
   return same;
}

static int took(int *last)
{
   int now = retro_atomic_load_acquire_int(&compiles);
   int n   = now - *last;
   *last   = now;
   return n;
}

int main(void)
{
   struct asker a[THREADS];
   d3d_pass_codes_t codes;
   d3d_pass_code_t  code;
   int last = 0;
   int damage;

   CHECK(d3d_pass_codes_init(&codes), "init");
   CHECK(ask_together(&codes, "one", a) && a[0].ok, "all get the bytecode");
   CHECK(took(&last) == 1, "one compile between them");
   CHECK(a[0].code.len == 67 && !memcmp((const char*)a[0].code.data + 64,
            "one", 3), "it is that source's");
   CHECK(ask_together(&codes, "broken", a) && !a[0].ok && !a[0].code.data,
         "one that does not compile fails for all");
   CHECK(took(&last) == 1, "tried once");
   CHECK(d3d_pass_code_get(&codes, "one", "p", "vs_5_0", &code)
         && !memcmp((const char*)code.data + 32, "vs_5_0", 6),
         "another target");
   CHECK(took(&last) == 1, "is another compile");
   CHECK(!d3d_pass_code_get(&codes, NULL, "p", "vs_5_0", &code), "no source");
   d3d_pass_codes_free(&codes);
   CHECK(!retro_atomic_load_acquire_int(&blobs), "every blob released");
   CHECK(num_stored == 2, "what compiled is stored");

   d3d_pass_codes_init(&codes);
   CHECK(ask_together(&codes, "one", a) && a[0].ok && a[0].code.len == 67,
         "the next preset has it");
   CHECK(took(&last) == 0, "without a compile");
   CHECK(retro_atomic_load_acquire_int(&views) == 1, "read once");
   d3d_pass_codes_free(&codes);
   CHECK(!retro_atomic_load_acquire_int(&views), "the entry let go");

   for (damage = 0; damage < 2; damage++)
   {
      if (damage)
         stored[0].data[40] ^= 1;
      else
         stored[0].len -= 1;
      d3d_pass_codes_init(&codes);
      CHECK(d3d_pass_code_get(&codes, "one", "p", "ps_5_0", &code)
            && code.len == 67 && !((const char*)code.data)[40],
            "a short or damaged entry is not used");
      CHECK(took(&last) == 1, "but compiled again");
      CHECK(num_stored == 2 && stored[0].len == 71 && !stored[0].data[40],
            "and replaced");
      d3d_pass_codes_free(&codes);
   }

   d3d_pass_codes_init(&codes);
   CHECK(d3d_pass_code_get_cg(&codes, "one", "p", "main", "ps_5_0", &code)
         && ((const char*)code.data)[0] == 1, "Cg's syntax");
   CHECK(d3d_pass_code_get_cg(&codes, "one", "p", "other", "ps_5_0", &code)
         && !strcmp((const char*)code.data + 8, "other"),
         "and another entry point");
   CHECK(took(&last) == 2, "are other compiles");
   CHECK(d3d_pass_code_get_cg(&codes, "one", "p", "main", "ps_5_0", &code)
         && !strcmp((const char*)code.data + 8, "main"), "told apart");
   CHECK(took(&last) == 0, "and kept");
   d3d_pass_codes_free(&codes);

   compiler_id = 2;
   d3d_pass_codes_init(&codes);
   CHECK(d3d_pass_code_get(&codes, "one", "p", "ps_5_0", &code),
         "another compiler");
   CHECK(took(&last) == 1, "compiles its own");
   d3d_pass_codes_free(&codes);
   d3d_pass_codes_free(&codes);

   /* A compile that the program's end leaves behind: no setting is read,
    * and it still stores what it made */
   {
      unsigned had = num_stored;
      d3d_pass_codes_init(&codes);
      settings_root = NULL;
      CHECK(d3d_pass_code_get(&codes, "late", "p", "ps_5_0", &code)
            && !told_dropped && num_stored == had + 1,
            "stored with the settings gone");
      d3d_pass_codes_drop(&codes);
      CHECK(!d3d_pass_code_get(&codes, "broken late", "p", "ps_5_0", &code)
            && told_dropped, "told that nobody waits");
      took(&last);
      d3d_pass_codes_free(&codes);
      d3d_pass_codes_init(&codes);
      CHECK(d3d_pass_code_get(&codes, "late", "p", "ps_5_0", &code)
            && took(&last) == 1 && num_stored == had + 1,
            "without a cache it is compiled and not stored");
      d3d_pass_codes_free(&codes);
   }
   CHECK(!retro_atomic_load_acquire_int(&blobs)
         && !retro_atomic_load_acquire_int(&views), "nothing held");

   if (failures)
      return 1;
   printf("d3d_pass_code: ok\n");
   return 0;
}
