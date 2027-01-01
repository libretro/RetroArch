/* What slang_process.c asks of the frontend, for the two tests here: a
 * cache that never hits, a logger that keeps the last word, and the
 * passes, read from memory. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

#include <boolean.h>

#include "gfx/video_shader_parse.h"
#include "gfx/drivers_shader/slang_process.h"
#include "gfx/video_defines.h"

/* --- the SPIR-V cache: always a miss, nothing kept ------------------ */

/* A key that tells the lanes' sources apart, since the blob table
 * lists live stages under it. */
static unsigned long key_sum(const char *s, unsigned long h)
{
   while (*s)
      h = h * 33 + (unsigned char)*s++;
   return h;
}

bool spirv_cache_compute_hash(const char *vertex_source,
      const char *fragment_source, const char *compiler, char *hash_out)
{
   sprintf(hash_out, "%08lx%08lx%08lx%08lx",
         key_sum(vertex_source, 5381) & 0xfffffffful,
         key_sum(fragment_source, 5381) & 0xfffffffful,
         key_sum(compiler, 5381) & 0xfffffffful,
         (unsigned long)(strlen(vertex_source) + strlen(fragment_source))
            & 0xfffffffful);
   return true;
}

bool spirv_cache_load(const char *hash, struct glslang_output *output)
{
   (void)hash;
   (void)output;
   return false;
}

bool spirv_cache_save(const char *hash, const struct glslang_output *output)
{
   (void)hash;
   (void)output;
   return true;
}

/* --- the frontend's logger ------------------------------------------ */

char last_error[512];

void RARCH_LOG_V(const char *tag, const char *fmt, va_list ap)
{
   (void)tag;
   (void)fmt;
   (void)ap;
}

void RARCH_LOG_BUFFER(uint8_t *data, size_t len)
{
   (void)data;
   (void)len;
}

void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }
void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }

/* what was said of a binary, for the tests to look for */
char last_warning[512];

void RARCH_WARN(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(last_warning, sizeof(last_warning), fmt, ap);
   va_end(ap);
}

void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(last_error, sizeof(last_error), fmt, ap);
   va_end(ap);
}

/* --- the passes ----------------------------------------------------- */

#define PASS_HEAD \
      "#version 450\n" \
      "layout(set = 0, binding = 0, std140) uniform UBO\n" \
      "{\n" \
      "   mat4 MVP;\n" \
      "} global;\n" \
      "layout(push_constant) uniform Push\n" \
      "{\n" \
      "   vec4 SourceSize;\n" \
      "   float STRENGTH;\n" \
      "} params;\n" \
      "#pragma parameter STRENGTH \"Strength\" 0.5 0.0 1.0 0.1\n" \
      "#pragma stage vertex\n" \
      "layout(location = 0) in vec4 Position;\n" \
      "layout(location = 1) in vec2 TexCoord;\n" \
      "layout(location = 0) out vec2 vTexCoord;\n" \
      "void main()\n" \
      "{\n" \
      "   gl_Position = global.MVP * Position;\n" \
      "   vTexCoord   = TexCoord;\n" \
      "}\n" \
      "#pragma stage fragment\n" \
      "layout(location = 0) in vec2 vTexCoord;\n" \
      "layout(location = 0) out vec4 FragColor;\n" \
      "layout(set = 0, binding = 2) uniform sampler2D Source;\n"

/* taken as a binary */
static const char plain_slang[] = PASS_HEAD
      "void main()\n"
      "{\n"
      "   FragColor = params.STRENGTH * texture(Source, vTexCoord\n"
      "         + params.SourceSize.zw);\n"
      "}\n";

/* its fragment stage has frexp(), which only the source has */
static const char source_only_slang[] = PASS_HEAD
      "void main()\n"
      "{\n"
      "   int e;\n"
      "   FragColor = params.STRENGTH * texture(Source, vTexCoord\n"
      "         + params.SourceSize.zw) + vec4(frexp(vTexCoord.x, e));\n"
      "}\n";

/* a lookup texture beside the picture */
static const char lut_slang[] = PASS_HEAD
      "layout(set = 0, binding = 3) uniform sampler2D LUT;\n"
      "void main()\n"
      "{\n"
      "   FragColor = params.STRENGTH * texture(LUT, texture(Source, vTexCoord\n"
      "         + params.SourceSize.zw).rg);\n"
      "}\n";

/* the media viewer's colours have no place in a read like this one */
static const char fixed_slang[] = PASS_HEAD
      "void main()\n"
      "{\n"
      "   FragColor = params.STRENGTH * textureGatherOffset(Source, vTexCoord,\n"
      "         ivec2(params.SourceSize.zw));\n"
      "}\n";

bool video_shader_source_read(const char *ident, char **buf, int64_t *len)
{
   const char *src = NULL;
   size_t n;
   if (!ident || !buf)
      return false;
   if (!strcmp(ident, "plain.slang"))
      src = plain_slang;
   else if (!strcmp(ident, "source-only.slang"))
      src = source_only_slang;
   else if (!strcmp(ident, "lut.slang"))
      src = lut_slang;
   else if (!strcmp(ident, "fixed.slang"))
      src = fixed_slang;
   if (!src)
      return false;
   n = strlen(src);
   if (!(*buf = (char*)malloc(n + 1)))
      return false;
   memcpy(*buf, src, n + 1);
   if (len)
      *len = (int64_t)n;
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

/* --- the rest of the frontend --------------------------------------- */

void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon; (void)category;
}

/* --- lrc_hash.c's: no file is hashed and no instruction asked for --- */

struct RFILE;
uint64_t cpu_features_get(void) { return 0; }
struct RFILE *filestream_open(const char *path, unsigned mode, unsigned hints)
{ (void)path; (void)mode; (void)hints; return NULL; }
int64_t filestream_read(struct RFILE *f, void *data, int64_t len)
{ (void)f; (void)data; (void)len; return -1; }
int64_t filestream_view(struct RFILE *f, int64_t len, const uint8_t **ptr)
{ (void)f; (void)len; (void)ptr; return -1; }
int filestream_close(struct RFILE *f) { (void)f; return 0; }
