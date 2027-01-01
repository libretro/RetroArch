/* gfx/drivers_shader/glslang_util.c's include cache.
 *
 * A leaf include that a shader names more than once is expanded once
 * and copied from the cache after that. The copy is checked against
 * the first expansion, the leaf is read from its source only once, and
 * every copy is to leave nothing behind, which ASan's leak check holds
 * to - with or without a caller-owned cache, and for the pragmas-only
 * read as for the full one.
 *
 * Several threads may expand through one cache at once: each is to get
 * what one alone gets. And a stage's source is what putting its lines
 * together one by one gives, whatever the files end their lines with.
 *
 * The sources are served from memory in place of video_shader_parse.c,
 * so nothing here touches the file system. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "gfx/drivers_shader/glslang_util.h"

static unsigned failures = 0;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
         failures++; \
      } \
   } while (0)

void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
void RARCH_DBG(const char *fmt, ...) { (void)fmt; }

/* ---- the sources ---- */
struct source
{
   const char *name;
   const char *text;
   retro_atomic_int_t reads;
};

static struct source sources[] =
{
   { "root.slang",
     "#version 450\n"
     "#pragma name Root\n"
     "#include \"leaf.inc\"\n"
     "void a() {}\n"
     "#include \"leaf.inc\"\n"
     "void b() {}\n"
     "#include \"leaf.inc\"\n", 0 },
   { "leaf.inc",
     "#pragma parameter LEAF \"Leaf\" 1.0 0.0 2.0 0.1\n"
     "float leaf() { return LEAF; }\n", 0 },
   { "stages.slang",
     "#version 450\r\n"
     "#pragma name Stages\r\n"
     "#pragma format R8G8B8A8_SRGB\n"
     "float com\rmon;\r\n"
     "#include \"mid.inc\"\n"
     "\n"
     "#pragma stage vertex\n"
     "void main() { v(); }\n"
     "#pragma parameter P \"P\" 1.0 0.0 1.0\n"
     "#pragma stage fragment\n"
     "#pragma stage fragment\n"
     "#include \"leaf.inc\"\n"
     "#pragma name \n"
     "void main() { f(); }", 0 },
   { "mid.inc",
     "#include \"leaf.inc\"\n"
     "#pragma stage vertex\n"
     "float mid;\n"
     "#pragma stage fragment\n"
     "#if 1\n"
     "#endif\n", 0 }
};

static struct source *source_find(const char *name)
{
   unsigned i;
   for (i = 0; i < sizeof(sources) / sizeof(sources[0]); i++)
      if (!strcmp(sources[i].name, name))
         return &sources[i];
   return NULL;
}

bool video_shader_source_read(const char *ident, char **buf, int64_t *len)
{
   struct source *src = ident ? source_find(ident) : NULL;
   size_t         n;
   if (!src || !buf)
      return false;
   n = strlen(src->text);
   if (!(*buf = (char*)malloc(n + 1)))
      return false;
   memcpy(*buf, src->text, n + 1);
   if (len)
      *len = (int64_t)n;
   retro_atomic_fetch_add_int(&src->reads, 1);
   return true;
}

bool video_shader_source_resolve(const char *parent, const char *name,
      char *s, size_t len)
{
   (void)parent;
   if (!name || !*name || !s || !len || strlen(name) >= len)
      return false;
   strcpy(s, name);
   return true;
}

const char *video_shader_source_ident_name(const char *ident)
{
   return (ident && *ident) ? ident : NULL;
}

bool video_shader_source_ident_is_slang(const char *ident)
{
   size_t n = ident ? strlen(ident) : 0;
   return n > 6 && !strcmp(ident + n - 6, ".slang");
}

/* ---- the lanes ---- */

/* How many lines of @buf are exactly @line. */
static unsigned count_lines(const struct shader_line_buf *buf,
      const char *line)
{
   size_t   i;
   unsigned n = 0;
   for (i = 0; i < buf->num_lines; i++)
   {
      const char *l = shader_line_buf_get(buf, i);
      if (l && !strcmp(l, line))
         n++;
   }
   return n;
}

static void reset_reads(void)
{
   unsigned i;
   for (i = 0; i < sizeof(sources) / sizeof(sources[0]); i++)
      retro_atomic_int_init(&sources[i].reads, 0);
}

static void lane_expand(const char *tag, void *cache, unsigned reads)
{
   struct shader_line_buf out;

   reset_reads();
   CHECK(shader_line_buf_init(&out), "line buffer");
   CHECK(glslang_read_shader_file_cached("root.slang", &out, true, false,
            cache), "the root expands");
   CHECK(count_lines(&out, "float leaf() { return LEAF; }") == 3,
         "each include of the leaf expands to its lines");
   CHECK(count_lines(&out, "void b() {}") == 1, "the root's own lines");
   CHECK((unsigned)retro_atomic_load_acquire_int(
            &source_find("leaf.inc")->reads) == reads,
         "the leaf is read at most once, and copied after that");
   shader_line_buf_free(&out);
   printf("      %-40s done\n", tag);
}

static void lane_pragmas(const char *tag, void *cache, unsigned reads)
{
   struct shader_line_buf out;

   reset_reads();
   CHECK(shader_line_buf_init(&out), "line buffer");
   CHECK(glslang_read_shader_pragmas_cached("root.slang", &out, cache),
         "the root's pragmas expand");
   CHECK(count_lines(&out,
            "#pragma parameter LEAF \"Leaf\" 1.0 0.0 2.0 0.1") == 3,
         "each include of the leaf gives its pragma");
   CHECK(count_lines(&out, "float leaf() { return LEAF; }") == 0,
         "and nothing else of it");
   CHECK((unsigned)retro_atomic_load_acquire_int(
            &source_find("leaf.inc")->reads) == reads,
         "the leaf is read at most once, and copied after that");
   shader_line_buf_free(&out);
   printf("      %-40s done\n", tag);
}

/* The source of @stage, a line at a time. */
static char *build_by_line(const struct shader_line_buf *lines,
      const char *stage)
{
   size_t i;
   char   name[64];
   bool   active = true;
   char  *out    = (char*)calloc(1, lines->len + 1);
   sprintf(name, "#pragma stage %s", stage);
   for (i = 0; out && i < lines->num_lines; i++)
   {
      const char *l = shader_line_buf_get(lines, i);
      if (!strncmp(l, "#pragma stage ", 14))
         active = !strcmp(l, name);
      else if (active && strncmp(l, "#pragma name ", 13)
            && strncmp(l, "#pragma format ", 15))
         strcat(strcat(out, l), "\n");
   }
   return out;
}

static void lane_stages(void *cache)
{
   static const char *const stage[] = { "vertex", "fragment", "neither" };
   struct shader_line_buf out;
   unsigned i;
   CHECK(shader_line_buf_init(&out), "line buffer");
   CHECK(glslang_read_shader_file_cached("stages.slang", &out, true, false,
            cache), "the root expands");
   CHECK(count_lines(&out, "float common;") == 1, "no carriage return is left");
   for (i = 0; i < 3; i++)
   {
      char *got  = glslang_build_stage_source(&out, stage[i]);
      char *want = build_by_line(&out, stage[i]);
      CHECK(got && want && !strcmp(got, want), "the stage's lines, in order");
      free(got);
      free(want);
   }
   shader_line_buf_free(&out);
   printf("      %-40s done\n", "stage sources");
}

/* ---- one cache, several threads ---- */
#define THREADS 4
#define ROUNDS  200

struct shared
{
   void              *cache;
   char              *want[2];
   retro_atomic_int_t wrong;
};

static void shared_thread(void *data)
{
   static const char *const root[2] = { "root.slang", "stages.slang" };
   struct shared *sh = (struct shared*)data;
   unsigned i;
   for (i = 0; i < 4; i++)
   {
      struct shader_line_buf out;
      char *got = NULL;
      if (     !shader_line_buf_init(&out)
            || !glslang_read_shader_file_cached(root[i & 1], &out, true,
               false, sh->cache)
            || !(got = glslang_build_stage_source(&out, "fragment"))
            || strcmp(got, sh->want[i & 1]))
         retro_atomic_fetch_add_int(&sh->wrong, 1);
      free(got);
      shader_line_buf_free(&out);
      if (     !shader_line_buf_init(&out)
            || !glslang_read_shader_pragmas_cached(root[i & 1], &out, sh->cache))
         retro_atomic_fetch_add_int(&sh->wrong, 1);
      shader_line_buf_free(&out);
   }
   /* the last to go frees it */
   glslang_include_cache_free(sh->cache);
}

static void lane_shared(void)
{
   static const char *const root[2] = { "root.slang", "stages.slang" };
   struct shared sh;
   unsigned i, round;
   retro_atomic_int_init(&sh.wrong, 0);
   for (i = 0; i < 2; i++)
   {
      struct shader_line_buf out;
      shader_line_buf_init(&out);
      CHECK(glslang_read_shader_file(root[i], &out, true, false), "alone");
      sh.want[i] = build_by_line(&out, "fragment");
      shader_line_buf_free(&out);
   }
   for (round = 0; round < ROUNDS; round++)
   {
      sthread_t *thread[THREADS];
      sh.cache = glslang_include_cache_new();
      for (i = 0; i < THREADS; i++)
      {
         glslang_include_cache_ref(sh.cache);
         thread[i] = sthread_create(shared_thread, &sh);
      }
      glslang_include_cache_free(sh.cache);
      for (i = 0; i < THREADS; i++)
         sthread_join(thread[i]);
   }
   CHECK(retro_atomic_load_acquire_int(&sh.wrong) == 0,
         "each thread gets what one alone gets");
   free(sh.want[0]);
   free(sh.want[1]);
   printf("      %-40s done\n", "one cache, several threads");
}

/* What was read is lent to whoever compiles from it, and nothing is read
 * for the asking */
static void lane_text(void *cache)
{
   size_t len             = 0;
   struct source *src     = source_find("root.slang");
   int reads              = retro_atomic_load_acquire_int(&src->reads);
   const char *text       = glslang_include_cache_text(cache, "root.slang", &len);
   CHECK(text && len == strlen(src->text) && !strcmp(text, src->text),
         "a file's own bytes");
   CHECK(text == glslang_include_cache_text(cache, "root.slang", &len),
         "lent, not copied");
   CHECK(!glslang_include_cache_text(cache, "none.slang", &len)
         && !glslang_include_cache_text(NULL, "root.slang", &len),
         "nothing for what was not read");
   CHECK(retro_atomic_load_acquire_int(&src->reads) == reads, "no read");
   printf("      %-40s done\n", "a file's text");
}

int main(void)
{
   void *cache;

   lane_expand("expand, cache scoped to the call", NULL, 1);
   lane_pragmas("pragmas, cache scoped to the call", NULL, 1);

   if ((cache = glslang_include_cache_new()))
   {
      /* The caller's cache outlives a root: the second root reads
       * the leaf from it, not from its source. */
      lane_expand("expand, caller's cache", cache, 1);
      lane_pragmas("pragmas, caller's cache", cache, 0);
      lane_expand("expand again, caller's cache", cache, 0);
      lane_stages(cache);
      lane_text(cache);
      glslang_include_cache_free(cache);
   }
   else
      CHECK(0, "a caller's cache");
   lane_stages(NULL);
   lane_shared();

   if (failures)
   {
      printf("[fail] slang_include_cache_test: %u check(s) failed\n", failures);
      return 1;
   }
   printf("[pass] slang_include_cache_test\n");
   return 0;
}
