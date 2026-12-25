/* The passes of a shader collection as Metal gets them.
 *
 *   find slang-shaders -name '*.slang' | ./passes <outdir>
 *
 * Each .slang file goes through the frontend's own include expansion and
 * stage split, and rslc makes both stages as Metal's binary and as source.
 * A pass the binary is made of is written as
 *
 *   <n>.vs.metallib  <n>.fs.metallib    what the driver hands to Metal
 *   <n>.vs.metal     <n>.fs.metal       what it hands over otherwise
 *   <n>.use                             what to draw it with
 *
 * and a line "<n> <path>" of <outdir>/passes.txt.  draw.m draws them.
 * Passes that are one program are written once.
 *
 * .use, in 32-bit words: the bytes of the vertex stage's UBO and push
 * block and of the fragment stage's, the bindings each stage samples as
 * a mask, then the four blocks, each to a multiple of 16 bytes.  Their
 * members hold what the filter chain gives them, a parameter what the
 * shader says it starts at. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

#include <boolean.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include <compat/strl.h>
#include <features/features_cpu.h>
#include <streams/file_stream.h>
#include <gfx/shaders/rslc.h>

#include "gfx/drivers_shader/glslang_util.h"

#define SIDE       64
#define MAX_PARAMS 1024
#define MAX_PASSES 8192

struct param
{
   char  id[64];
   float value;
};

static struct param params[MAX_PARAMS];
static unsigned     param_count;
static uint64_t     seen[MAX_PASSES];
static unsigned     pass_count;

void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }
void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }

/* The hashes of files, which nothing here asks lrc_hash.c for */
uint64_t cpu_features_get(void) { return 0; }
RFILE *filestream_open(const char *path, unsigned mode, unsigned hints)
{
   (void)path;
   (void)mode;
   (void)hints;
   return NULL;
}
int64_t filestream_read(RFILE *stream, void *data, int64_t len)
{
   (void)stream;
   (void)data;
   (void)len;
   return -1;
}
int64_t filestream_view(RFILE *stream, int64_t len, const uint8_t **ptr)
{
   (void)stream;
   (void)len;
   (void)ptr;
   return -1;
}
int filestream_close(RFILE *stream) { (void)stream; return 0; }

bool video_shader_source_read(const char *ident, char **buf, int64_t *len)
{
   FILE *f;
   long  n;
   char *data = NULL;

   *buf = NULL;
   if (!ident || !*ident || !(f = fopen(ident, "rb")))
      return false;
   if (     fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0
         || fseek(f, 0, SEEK_SET) || !(data = (char*)malloc((size_t)n + 1))
         || fread(data, 1, (size_t)n, f) != (size_t)n)
   {
      free(data);
      fclose(f);
      return false;
   }
   fclose(f);
   data[n] = '\0';
   *buf    = data;
   if (len)
      *len = n;
   return true;
}

bool video_shader_source_resolve(const char *parent, const char *name,
      char *s, size_t len)
{
   if (!name || !*name || !s || !len)
      return false;
   if (!parent || !*parent)
      strlcpy(s, name, len);
   else
      fill_pathname_resolve_relative(s, parent, name, len);
   return s[0] != '\0';
}

const char *video_shader_source_ident_name(const char *ident)
{
   return ident && *ident ? path_basename_nocompression(ident) : NULL;
}

bool video_shader_source_ident_is_slang(const char *ident)
{
   return ident && *ident
      && string_is_equal(path_get_extension(ident), "slang");
}

/* #pragma parameter ID "Description" initial min max step */
static void read_params(const struct shader_line_buf *lines, size_t count)
{
   size_t i;
   param_count = 0;
   for (i = 0; i < count && param_count < MAX_PARAMS; i++)
   {
      const char *line = shader_line_buf_get(lines, i);
      const char *end  = line ? strrchr(line, '"') : NULL;
      double value;
      if (     end && !strncmp(line, "#pragma parameter", 17)
            && sscanf(line + 17, "%63s", params[param_count].id) == 1
            && sscanf(end + 1, "%lf", &value) == 1)
         params[param_count++].value = (float)value;
   }
}

static bool ends_with(const char *s, const char *tail)
{
   size_t n = strlen(s), m = strlen(tail);
   return n >= m && !strcmp(s + n - m, tail);
}

static void put_float(uint8_t *at, float v) { memcpy(at, &v, 4); }

/* One member as the filter chain would have it */
static void fill_member(uint8_t *at, uint32_t room, const char *name,
      const struct rslc_member *m)
{
   unsigned i;
   if (m->cols == 4 && m->rows == 4)
   {
      for (i = 0; i < 4 && i * 20 + 4 <= room; i++)
         put_float(at + i * 20, 1.0f);
      return;
   }
   if (m->base == RSLC_BASE_FLOAT && m->rows == 4 && room >= 16)
   {
      bool size = strstr(name, "Size") != NULL;
      put_float(at,      size ? (float)SIDE : 1.0f);
      put_float(at + 4,  size ? (float)SIDE : 1.0f);
      put_float(at + 8,  size ? 1.0f / SIDE : 1.0f);
      put_float(at + 12, size ? 1.0f / SIDE : 1.0f);
      return;
   }
   if (m->base == RSLC_BASE_FLOAT)
   {
      float v = 0.0f;
      for (i = 0; i < param_count; i++)
         if (!strcmp(params[i].id, name))
         {
            v = params[i].value;
            break;
         }
      if (i == param_count)
      {
         if (ends_with(name, "Aspect") || ends_with(name, "AspectRotated"))
            v = 4.0f / 3.0f;
         else if (ends_with(name, "FPS"))
            v = 60.0f;
      }
      for (i = 0; i < m->rows && i * 4 + 4 <= room; i++)
         put_float(at + i * 4, v);
      return;
   }
   if (room >= 4)
   {
      /* FrameCount, FrameDirection and the like */
      uint32_t v = !strcmp(name, "FrameTimeDelta") ? 16667
         : (!strncmp(name, "Frame", 5) || !strncmp(name, "Total", 5)) ? 1 : 0;
      memcpy(at, &v, 4);
   }
}

static uint8_t *fill_block(const struct rslc_result *r,
      const struct rslc_block *b, uint32_t *size)
{
   uint32_t i;
   uint8_t *data;
   const struct rslc_member *m;
   *size = 0;
   if (!b->present || !b->size)
      return NULL;
   *size = (b->size + 15) & ~(uint32_t)15;
   if (!(data = (uint8_t*)calloc(1, *size)))
      exit(2);
   m = (const struct rslc_member*)((const char*)r->blob + b->members);
   for (i = 0; i < b->member_count; i++)
      if (m[i].offset < b->size)
         fill_member(data + m[i].offset, b->size - m[i].offset,
               RSLC_STR(r->blob, m[i].name), &m[i]);
   return data;
}

static uint32_t sampled(const struct rslc_result *r)
{
   uint32_t i, mask = 0;
   const struct rslc_sampler *s = (const struct rslc_sampler*)
      ((const char*)r->blob + r->refl->samplers);
   for (i = 0; i < r->refl->sampler_count; i++)
      if (s[i].binding < 32)
         mask |= (uint32_t)1 << s[i].binding;
   return mask;
}

static uint64_t hash(uint64_t h, const char *s)
{
   while (*s)
      h = (h ^ (unsigned char)*s++) * (((uint64_t)1 << 40) + 0x1b3);
   return h;
}

static void write_file(const char *dir, unsigned n, const char *ext,
      const void *data, size_t len)
{
   char  path[1024];
   FILE *f;
   snprintf(path, sizeof(path), "%s/%u.%s", dir, n, ext);
   if (!(f = fopen(path, "wb")) || fwrite(data, 1, len, f) != len || fclose(f))
   {
      fprintf(stderr, "cannot write %s\n", path);
      exit(2);
   }
}

static void write_use(const char *dir, unsigned n,
      const struct rslc_result *vs, const struct rslc_result *fs)
{
   uint32_t head[6];
   uint8_t *block[4], *all;
   size_t   len = sizeof(head);
   unsigned i;
   block[0] = fill_block(vs, &vs->refl->ubo,  &head[0]);
   block[1] = fill_block(vs, &vs->refl->push, &head[1]);
   block[2] = fill_block(fs, &fs->refl->ubo,  &head[2]);
   block[3] = fill_block(fs, &fs->refl->push, &head[3]);
   head[4]  = sampled(vs);
   head[5]  = sampled(fs);
   if (!(all = (uint8_t*)malloc(len + head[0] + head[1] + head[2] + head[3])))
      exit(2);
   memcpy(all, head, sizeof(head));
   for (i = 0; i < 4; i++)
   {
      if (head[i])
         memcpy(all + len, block[i], head[i]);
      len += head[i];
      free(block[i]);
   }
   write_file(dir, n, "use", all, len);
   free(all);
}

enum outcome { MADE = 0, AGAIN, NO_FILE, NO_SOURCE, NO_BINARY, NOT_DRAWN, OUTCOMES };

static enum outcome one(const char *dir, const char *path)
{
   static const enum rslc_stage stage[2] = { RSLC_STAGE_VERTEX, RSLC_STAGE_FRAGMENT };
   struct shader_line_buf lines;
   struct rslc_opts   opts;
   struct rslc_result msl[2], air[2];
   char  *src[2];
   char   err[256];
   uint64_t h       = ((uint64_t)0xcbf29ce4 << 32) | 0x84222325u;
   enum outcome out = NO_FILE;
   unsigned i;

   memset(msl, 0, sizeof(msl));
   memset(air, 0, sizeof(air));
   memset(&opts, 0, sizeof(opts));
   opts.err     = err;
   opts.err_cap = sizeof(err);
   if (!shader_line_buf_init(&lines))
      exit(2);
   if (!glslang_read_shader_file(path, &lines, true, false))
   {
      shader_line_buf_free(&lines);
      return NO_FILE;
   }
   read_params(&lines, lines.num_lines);
   src[0] = glslang_build_stage_source(&lines, "vertex");
   src[1] = glslang_build_stage_source(&lines, "fragment");
   shader_line_buf_free(&lines);

   for (i = 0; i < 2 && src[0] && src[1]; i++)
   {
      err[0]       = '\0';
      out          = NO_SOURCE;
      opts.dst     = RSLC_DST_MSL;
      opts.version = 20000;
      if (!rslc_compile(src[i], strlen(src[i]), stage[i], &opts, &msl[i]))
         break;
      out          = NO_BINARY;
      opts.dst     = RSLC_DST_AIR;
      opts.version = RSLC_AIR_MACOS;
      if (!rslc_compile(src[i], strlen(src[i]), stage[i], &opts, &air[i]))
         break;
      h   = hash(h, msl[i].text);
      out = MADE;
   }
   if (out == NO_SOURCE || out == NO_BINARY)
      printf("%s %s: %s\n", out == NO_SOURCE ? "no source" : "no binary", path, err);
   /* the picture there is to read is one of floats */
   if (out == MADE && (strstr(msl[1].text, "texture2d<uint") || strstr(msl[1].text, "texture2d<int")))
      out = NOT_DRAWN;
   for (i = 0; out == MADE && i < pass_count; i++)
      if (seen[i] == h)
         out = AGAIN;
   if (out == MADE && pass_count == MAX_PASSES)
   {
      fprintf(stderr, "more than %u passes\n", MAX_PASSES);
      exit(2);
   }
   if (out == MADE)
   {
      unsigned n = pass_count;
      seen[pass_count++] = h;
      write_file(dir, n, "vs.metallib", air[0].spirv, air[0].spirv_len * 4);
      write_file(dir, n, "fs.metallib", air[1].spirv, air[1].spirv_len * 4);
      write_file(dir, n, "vs.metal", msl[0].text, msl[0].text_len);
      write_file(dir, n, "fs.metal", msl[1].text, msl[1].text_len);
      write_use(dir, n, &air[0], &air[1]);
   }
   for (i = 0; i < 2; i++)
   {
      rslc_result_free(&msl[i], &opts);
      rslc_result_free(&air[i], &opts);
      free(src[i]);
   }
   return out;
}

int main(int argc, char **argv)
{
   char     line[2048], list[1024];
   unsigned count[OUTCOMES];
   FILE    *f;

   if (argc != 2)
   {
      fprintf(stderr, "usage: find <shaders> -name '*.slang' | %s <outdir>\n", argv[0]);
      return 2;
   }
   memset(count, 0, sizeof(count));
   snprintf(list, sizeof(list), "%s/passes.txt", argv[1]);
   if (!(f = fopen(list, "w")))
   {
      fprintf(stderr, "cannot write %s\n", list);
      return 2;
   }
   while (fgets(line, sizeof(line), stdin))
   {
      enum outcome o;
      line[strcspn(line, "\r\n")] = '\0';
      if (!line[0])
         continue;
      o = one(argv[1], line);
      count[o]++;
      if (o == MADE)
         fprintf(f, "%u %s\n", pass_count - 1, line);
   }
   fclose(f);
   printf("%u passes; %u more are one of them, %u read integer textures,\n"
         "%u have no binary, %u no source either, %u cannot be read\n",
         count[MADE], count[AGAIN], count[NOT_DRAWN], count[NO_BINARY],
         count[NO_SOURCE], count[NO_FILE]);
   return count[MADE] ? 0 : 1;
}
