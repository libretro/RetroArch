/* A pass made for the Metal driver as Metal's own binary.
 *
 * The real slang_process() with rslc: asked for it, a pass comes back as
 * two .metallib and no source, bound exactly as the source is; so does
 * one whose frame reads are rewritten, and the HDR variant. A pass one
 * of whose stages the binary has no form for comes back as source, both
 * stages, as though it had not been asked for, and the preset has its
 * parameters and history once. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <gfx/shaders/rslc.h>

#include "gfx/video_shader_parse.h"
#include "gfx/drivers_shader/slang_process.h"
#include "gfx/drivers_shader/slang_blob.h"

extern char last_warning[512];

static unsigned failures = 0;

#define CHECK(cond) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         failures++; \
      } \
   } while (0)

static struct video_shader shader;
static slang_lent_t lent;
static float mvp[16], source_size[4], rows[12], rect[12];
static void *source_view, *original_view;

static void sem_free(pass_semantics_t *sem)
{
   unsigned i;
   free(sem->textures);
   for (i = 0; i < SLANG_CBUFFER_MAX; i++)
      free(sem->cbuffers[i].uniforms);
   slang_blob_unref(sem->air[0]);
   slang_blob_unref(sem->air[1]);
   memset(sem, 0, sizeof(*sem));
}

static void text_free(void)
{
   free(shader.pass[0].source.string.vertex);
   free(shader.pass[0].source.string.fragment);
   shader.pass[0].source.string.vertex   = NULL;
   shader.pass[0].source.string.fragment = NULL;
}

static bool is_metallib(const struct slang_blob *b)
{
   return b && b->nwords > 22 && !memcmp(b->words, "MTLB", 4)
      /* the file's own length, at byte 16 */
      && b->words[4] == b->nwords * 4;
}

/* What the driver binds by is the same whichever form the pass takes */
static bool same_bindings(const pass_semantics_t *a, const pass_semantics_t *b)
{
   int i;
   unsigned j;
   if (a->texture_count != b->texture_count || a->format != b->format
         || a->frame_in_place != b->frame_in_place)
      return false;
   for (i = 0; i < a->texture_count; i++)
      if (     a->textures[i].texture_data != b->textures[i].texture_data
            || a->textures[i].binding      != b->textures[i].binding
            || a->textures[i].stage_mask   != b->textures[i].stage_mask)
         return false;
   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      const cbuffer_sem_t *x = &a->cbuffers[j], *y = &b->cbuffers[j];
      if (     x->size != y->size || x->binding != y->binding
            || x->stage_mask != y->stage_mask
            || x->uniform_count != y->uniform_count)
         return false;
      for (i = 0; i < x->uniform_count; i++)
         if (     x->uniforms[i].offset != y->uniforms[i].offset
               || x->uniforms[i].size   != y->uniforms[i].size
               || strcmp(x->uniforms[i].id, y->uniforms[i].id))
            return false;
   }
   return true;
}

static void map_init(semantics_map_t *map, bool colour, bool in_place)
{
   memset(map, 0, sizeof(*map));
   map->textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL].image = &original_view;
   map->textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL].size  = source_size;
   map->textures[SLANG_TEXTURE_SEMANTIC_SOURCE].image   = &source_view;
   map->textures[SLANG_TEXTURE_SEMANTIC_SOURCE].size    = source_size;
   map->uniforms[SLANG_SEMANTIC_MVP]                    = mvp;
   map->viewer_colour = colour;
   if (colour)
   {
      map->uniforms[SLANG_SEMANTIC_VIEWER_COLOUR0] = rows;
      map->uniforms[SLANG_SEMANTIC_VIEWER_COLOUR1] = rows + 4;
      map->uniforms[SLANG_SEMANTIC_VIEWER_COLOUR2] = rows + 8;
   }
   if (in_place)
   {
      map->uniforms[SLANG_SEMANTIC_ORIGINAL_RECT]   = rect;
      map->uniforms[SLANG_SEMANTIC_ORIGINAL_CLAMP]  = rect + 4;
      map->uniforms[SLANG_SEMANTIC_ORIGINAL_TEXELS] = rect + 8;
   }
}

static void check_pass(const char *path, bool binary, bool colour,
      bool in_place, unsigned target)
{
   semantics_map_t map;
   pass_semantics_t as_source, sem;

   memset(&as_source, 0, sizeof(as_source));
   /* whatever was there, the references are the call's to set */
   memset(&sem, 0, sizeof(sem));
   sem.air[0] = sem.air[1] = (struct slang_blob*)&map;
   memset(&shader, 0, sizeof(shader));
   shader.passes = 1;
   strcpy(shader.pass[0].source.path, path);
   map_init(&map, colour, in_place);

   CHECK(slang_process(&shader, 0, RARCH_SHADER_METAL, 20000, &map, &as_source));
   CHECK(shader.pass[0].source.string.vertex && shader.pass[0].source.string.fragment);
   CHECK(!as_source.air[0] && !as_source.air[1]);
   text_free();
   memset(&shader, 0, sizeof(shader));
   shader.passes = 1;
   strcpy(shader.pass[0].source.path, path);

   map.air         = true;
   map.air_target  = target;
   last_warning[0] = '\0';
   CHECK(slang_process(&shader, 0, RARCH_SHADER_METAL, 20000, &map, &sem));
   CHECK(shader.num_parameters == 1);
   CHECK(same_bindings(&as_source, &sem));
   if (binary)
   {
      CHECK(is_metallib(sem.air[0]) && is_metallib(sem.air[1]));
      CHECK(sem.air[0] != sem.air[1]);
      CHECK(!shader.pass[0].source.string.vertex);
      CHECK(!shader.pass[0].source.string.fragment);
      CHECK(!last_warning[0]);
   }
   else
   {
      CHECK(!sem.air[0] && !sem.air[1]);
      CHECK(shader.pass[0].source.string.vertex
            && strstr(shader.pass[0].source.string.vertex, "main0"));
      CHECK(shader.pass[0].source.string.fragment
            && strstr(shader.pass[0].source.string.fragment, "frexp"));
      CHECK(strstr(last_warning, "air: ") != NULL);
   }
   text_free();
   sem_free(&sem);

   /* and for a preset that is only read */
   memset(&lent, 0, sizeof(lent));
   CHECK(slang_process_lent(&shader, &lent, 0, RARCH_SHADER_METAL, 20000, &map, &sem));
   CHECK(binary == (sem.air[0] != NULL) && binary == (sem.air[1] != NULL));
   CHECK(binary == !lent.vertex[0] && binary == !lent.fragment[0]);
   free(lent.vertex[0]);
   free(lent.fragment[0]);
   sem_free(&sem);
   sem_free(&as_source);
}

int main(void)
{
   unsigned target, i;
   semantics_map_t map;
   pass_semantics_t sem;
   size_t live;
   unsigned reused;

   for (target = RSLC_AIR_MACOS; target <= RSLC_AIR_IOS; target++)
      for (i = 0; i < 4; i++)
      {
         if (i == 3)
            continue; /* a driver sets one or the other */
         check_pass("plain.slang", true, i == 1, i == 2, target);
         check_pass("source-only.slang", false, i == 1, i == 2, target);
      }

   /* HLSL has no use for the request */
   memset(&shader, 0, sizeof(shader));
   shader.passes = 1;
   strcpy(shader.pass[0].source.path, "plain.slang");
   map_init(&map, false, false);
   map.air = true;
   CHECK(slang_process(&shader, 0, RARCH_SHADER_HLSL, 50, &map, &sem));
   CHECK(!sem.air[0] && !sem.air[1] && shader.pass[0].source.string.vertex);
   text_free();
   sem_free(&sem);

   /* nothing of theirs outlives the last reference */
   slang_blob_table_stats(&live, &reused);
   CHECK(live == 0);

   printf(failures ? "%u failures\n" : "slang_air_test: ok\n", failures);
   return failures != 0;
}
