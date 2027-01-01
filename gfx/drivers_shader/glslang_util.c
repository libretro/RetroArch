/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2017 - Hans-Kristian Arntzen
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <retro_miscellaneous.h>
#include <retro_atomic.h>
#include <compat/intrinsics.h>
#include <compat/strl.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "glslang_util.h"
#include "../../verbosity.h"

/* -------------------------------------------------------------------
 * shader_line_buf implementation
 * ------------------------------------------------------------------- */

#define SHADER_LINE_BUF_INITIAL_DATA_CAP  4096
#define SHADER_LINE_BUF_INITIAL_LINES_CAP 128

bool shader_line_buf_init(struct shader_line_buf *buf)
{
   size_t offsets_bytes = SHADER_LINE_BUF_INITIAL_LINES_CAP * sizeof(size_t);
   /* Allocate data and offsets in one block: [data | offsets] */
   char *block = (char*)malloc(SHADER_LINE_BUF_INITIAL_DATA_CAP + offsets_bytes);
   if (!block)
      return false;

   buf->data          = block;
   buf->len           = 0;
   buf->cap           = SHADER_LINE_BUF_INITIAL_DATA_CAP;

   buf->line_offsets  = (size_t*)(block + SHADER_LINE_BUF_INITIAL_DATA_CAP);
   buf->num_lines     = 0;
   buf->lines_cap     = SHADER_LINE_BUF_INITIAL_LINES_CAP;
   buf->_single_alloc = true;
   return true;
}

void shader_line_buf_free(struct shader_line_buf *buf)
{
   if (buf->_single_alloc)
   {
      free(buf->data);   /* frees the whole block */
   }
   else
   {
      if (buf->data)
         free(buf->data);
      if (buf->line_offsets)
         free(buf->line_offsets);
   }
   buf->data          = NULL;
   buf->line_offsets  = NULL;
   buf->len           = 0;
   buf->cap           = 0;
   buf->num_lines     = 0;
   buf->lines_cap     = 0;
   buf->_single_alloc = false;
}

/* Callers probe stored lines with fixed-width prefix compares such as
 * memcmp(line, "#pragma parameter ", 18); memcmp may read all n bytes
 * even when an earlier byte already differs, so a short line stored at
 * the very end of the data block would be read past the allocation.
 * Keep PROBE_SLACK zeroed, addressable bytes beyond buf->len at all
 * times so every such probe stays inside the block and reads defined
 * bytes.  32 covers the longest probe literal with margin. */
#define SHADER_LINE_BUF_PROBE_SLACK 32

/* Make room for @data_bytes more bytes of text and @lines more line
 * offsets.  The two arrays start life in one allocation; growing
 * either splits the pair, so each branch below moves the other array
 * to an allocation of its own before releasing the combined block. */
static bool shader_line_buf_reserve(struct shader_line_buf *buf,
      size_t data_bytes, size_t lines)
{
   /* Single data-capacity check */
   {
      size_t total_data = data_bytes;
      size_t needed = buf->len + total_data + SHADER_LINE_BUF_PROBE_SLACK;
      if (needed > buf->cap)
      {
         size_t new_cap = buf->cap;
         char  *tmp;
         while (new_cap < needed)
            new_cap *= 2;
         if (buf->_single_alloc)
         {
            size_t *old_offsets = buf->line_offsets;
            size_t  off_bytes  = buf->lines_cap * sizeof(size_t);
            tmp = (char*)malloc(new_cap);
            if (!tmp)
               return false;
            memcpy(tmp, buf->data, buf->len);
            buf->line_offsets = (size_t*)malloc(off_bytes);
            if (!buf->line_offsets)
            {
               free(tmp);
               buf->line_offsets = old_offsets;
               return false;
            }
            memcpy(buf->line_offsets, old_offsets, buf->num_lines * sizeof(size_t));
            free(buf->data); /* frees old combined block */
            buf->data          = tmp;
            buf->cap           = new_cap;
            buf->_single_alloc = false;
         }
         else
         {
            tmp = (char*)realloc(buf->data, new_cap);
            if (!tmp)
               return false;
            buf->data = tmp;
            buf->cap  = new_cap;
         }
      }
   }

   /* Single line_offsets capacity check */
   if (buf->num_lines + lines > buf->lines_cap)
   {
      size_t  new_lcap = buf->lines_cap;
      while (new_lcap < buf->num_lines + lines)
         new_lcap *= 2;
      if (buf->_single_alloc)
      {
         size_t *new_off = (size_t*)malloc(new_lcap * sizeof(size_t));
         if (!new_off)
            return false;
         memcpy(new_off, buf->line_offsets, buf->num_lines * sizeof(size_t));
         /* The combined block holds both arrays, so growing one of
          * them splits the pair: the offsets move to the allocation
          * above and the data is copied to one of its own, after
          * which the combined block is released once. */
         {
            char *new_data = (char*)malloc(buf->cap);
            if (!new_data)
            {
               free(new_off);
               return false;
            }
            memcpy(new_data, buf->data, buf->len);
            free(buf->data); /* frees combined block */
            buf->data = new_data;
         }
         buf->line_offsets  = new_off;
         buf->lines_cap     = new_lcap;
         buf->_single_alloc = false;
      }
      else
      {
         size_t *tmp = (size_t*)realloc(buf->line_offsets,
               new_lcap * sizeof(size_t));
         if (!tmp)
            return false;
         buf->line_offsets = tmp;
         buf->lines_cap   = new_lcap;
      }
   }

   return true;
}

static bool shader_line_buf_append_batch(struct shader_line_buf *buf,
      const char *const *lines, const size_t *lens, size_t count)
{
   size_t i;
   size_t total_data = 0;

   for (i = 0; i < count; i++)
      total_data += lens[i] + 1; /* +1 for null terminator */

   if (!shader_line_buf_reserve(buf, total_data, count))
      return false;

   /* Bulk copy all lines — no further checks needed */
   for (i = 0; i < count; i++)
   {
      buf->line_offsets[buf->num_lines++] = buf->len;
      memcpy(buf->data + buf->len, lines[i], lens[i]);
      buf->len              += lens[i];
      buf->data[buf->len++]  = '\0';
   }
   /* Zero the probe slack past the live data (reserved by the
    * capacity check above) so prefix probes on the final line read
    * defined, in-bounds bytes. */
   memset(buf->data + buf->len, 0, SHADER_LINE_BUF_PROBE_SLACK);
   return true;
}

/* Append an already-built run of lines: @data is the NUL-separated
 * text as it sits in a shader_line_buf, @offsets the position of each
 * line within it.  The text goes in with one copy and the offsets are
 * rebased onto the end of @buf. */
static bool shader_line_buf_append_block(struct shader_line_buf *buf,
      const char *data, size_t len, const size_t *offsets, size_t lines)
{
   size_t i;
   size_t base;

   if (!lines)
      return true;
   if (!shader_line_buf_reserve(buf, len, lines))
      return false;

   base = buf->len;
   memcpy(buf->data + base, data, len);
   buf->len += len;

   for (i = 0; i < lines; i++)
      buf->line_offsets[buf->num_lines++] = base + offsets[i];

   memset(buf->data + buf->len, 0, SHADER_LINE_BUF_PROBE_SLACK);
   return true;
}

static bool shader_line_buf_append(struct shader_line_buf *buf,
      const char *line, size_t line_len)
{
   char *dst;
   if (     (     buf->len + line_len + 1 + SHADER_LINE_BUF_PROBE_SLACK > buf->cap
               || buf->num_lines == buf->lines_cap)
         && !shader_line_buf_reserve(buf, line_len + 1, 1))
      return false;
   dst = buf->data + buf->len;
   buf->line_offsets[buf->num_lines++] = buf->len;
   memcpy(dst, line, line_len);
   /* the terminator and the probe slack */
   memset(dst + line_len, 0, 1 + SHADER_LINE_BUF_PROBE_SLACK);
   buf->len += line_len + 1;
   return true;
}

const char *shader_line_buf_get(const struct shader_line_buf *buf, size_t index)
{
   return buf->data + buf->line_offsets[index];
}

/* Copy the quoted include filename out of @line into @s.
 *
 * The name is handed back as a copy rather than by NUL-splicing the
 * closing quote in place: the line scanner is moving to spans over a
 * buffer it does not own, so it cannot write into it.  @s is bounded
 * and the name is truncated to fit, which is what the caller's
 * fill_pathname_resolve_relative() did with an over-long name anyway. */
static bool slang_get_include_file(const char *line, size_t len,
      char *s, size_t s_len)
{
   const char *end;
   const char *start = (const char*)memchr(line, '\"', len);
   size_t n;

   if (!start || s_len == 0)
      return false;

   start++;
   len -= (size_t)(start - line);

   if (!(end = (const char*)memchr(start, '\"', len)))
      return false;

   n = (size_t)(end - start);
   if (n > s_len - 1)
      n = s_len - 1;
   memcpy(s, start, n);
   s[n] = '\0';
   return true;
}

bool slang_texture_semantic_is_array(enum slang_texture_semantic sem)
{
   switch (sem)
   {
      case SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY:
      case SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT:
      case SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK:
      case SLANG_TEXTURE_SEMANTIC_USER:
         return true;

      default:
         break;
   }

   return false;
}

enum slang_texture_semantic slang_name_to_texture_semantic_array(
      const char *name, const char **names, unsigned *index)
{
   unsigned i;

   for (i = 0; *names; i++, names++)
   {
      enum slang_texture_semantic semantic = (enum slang_texture_semantic)i;
      const char *n = name;
      const char *s = *names;

      /* Compare characters until the name string is exhausted */
      while (*s && *n == *s)
      {
         n++;
         s++;
      }

      /* If we didn't reach the end of *names, it's not a match */
      if (*s)
         continue;

      if (slang_texture_semantic_is_array(semantic))
      {
         /* Prefix matched — remainder is the array index */
         *index = (unsigned)strtoul(n, NULL, 10);
         return semantic;
      }
      else
      {
         /* Exact match required — name must also be exhausted */
         if (*n == '\0')
         {
            *index = 0;
            return semantic;
         }
      }
   }
   return SLANG_INVALID_TEXTURE_SEMANTIC;
}

/* -------------------------------------------------------------------
 * Static feature-define strings (compile-time constants)
 * ------------------------------------------------------------------- */
static const char _define_originalaspect[] = "#define _HAS_ORIGINALASPECT_UNIFORMS";
static const char _define_frametime[]      = "#define _HAS_FRAMETIME_UNIFORMS";
static const char _define_sensor[]         = "#define _HAS_SENSOR_UNIFORMS";
static const char _define_swapcount[]      = "#define _HAS_SWAPCOUNT_UNIFORM";
static const char _ext_line_directive[]    = "#extension GL_GOOGLE_cpp_style_line_directive : require";

#define DEFINE_ORIGINALASPECT_LEN (sizeof(_define_originalaspect) - 1)
#define DEFINE_FRAMETIME_LEN      (sizeof(_define_frametime) - 1)
#define DEFINE_SENSOR_LEN         (sizeof(_define_sensor) - 1)
#define DEFINE_SWAPCOUNT_LEN      (sizeof(_define_swapcount) - 1)
#define EXT_LINE_DIRECTIVE_LEN    (sizeof(_ext_line_directive) - 1)

static bool emit_feature_defines(struct shader_line_buf *output)
{
   static const char *const lines[4] = {
      _define_originalaspect,
      _define_frametime,
      _define_sensor,
      _define_swapcount
   };
   static const size_t lens[4] = {
      DEFINE_ORIGINALASPECT_LEN,
      DEFINE_FRAMETIME_LEN,
      DEFINE_SENSOR_LEN,
      DEFINE_SWAPCOUNT_LEN
   };
   return shader_line_buf_append_batch(output, lines, lens, 4);
}

/* Build a "#line N \"file\"" directive into tmp using a precomputed suffix.
 * Returns the total length written. */
static size_t build_line_directive(char *tmp, size_t tmp_size,
      unsigned lineno, const char *suffix, size_t suffix_len)
{
   size_t n = (size_t)snprintf(tmp, tmp_size, "#line %u", lineno);
   if (n + suffix_len < tmp_size)
   {
      memcpy(tmp + n, suffix, suffix_len);
      n += suffix_len;
      tmp[n] = '\0';
   }
   return n;
}

/* -------------------------------------------------------------------
 * glslang_read_shader_file
 * ------------------------------------------------------------------- */
/* Include cache for one root read.
 *
 * Shader packs share helper .inc files across passes, and a helper may
 * itself include another, so expanding one preset re-reads the same
 * handful of files many times over: a 24-pass preset over 8 shared
 * helpers issues 384 reads for 32 distinct files, a 12x duplication,
 * pulling 1 MB off disk for 80 KB of distinct content.  The SPIR-V
 * cache does not avoid it - spirv_cache_compute_hash() keys on the
 * fully preprocessed source, so every include has to be read and
 * expanded before the cache can be consulted.  These reads therefore
 * happen on every preset load, hit or miss, and where an open costs
 * milliseconds rather than microseconds - SD cards, console storage -
 * they are what makes loading a large preset slow.
 *
 * So keep the contents of each file read while expanding one root, and
 * serve repeats from memory.  A caller that expands a whole preset hands
 * one cache to all of it, which also makes it a consistent snapshot:
 * every pass sees the same helper text even if something rewrites it
 * mid-load.
 *
 * Several threads may expand through one cache at once: an entry is
 * whole when it goes on the list and stays there until the cache is
 * freed, and an expansion is put on its entry once, by whoever makes it
 * first.  Two that miss the same file at the same time both read it.
 * Without pointer atomics there is one thread. */
#ifdef RETRO_ATOMIC_HAS_PTR
#define slang_include_ptr_t             retro_atomic_ptr_t
#define slang_include_ptr_load(p)       retro_atomic_load_acquire_ptr(p)
#define slang_include_ptr_cas(p, o, n)  retro_atomic_cas_ptr(p, o, n)
#define slang_include_ptr_init(p)       retro_atomic_ptr_init(p, NULL)
#else
#define slang_include_ptr_t             void*
#define slang_include_ptr_load(p)       (*(p))
#define slang_include_ptr_cas(p, o, n)  (*(p) = (void*)(n), 1)
#define slang_include_ptr_init(p)       (*(p) = NULL)
#endif

/* The lines a file expands to when it is included, in the
 * shader_line_buf layout: the offset of each line, then the
 * NUL-separated text, in one allocation.  An include expands the same
 * way wherever it appears - the '#line' directive that returns to the
 * parent is written by the parent after the recursive call - so one
 * capture serves every pass that includes it. */
struct slang_include_run
{
   size_t len;
   size_t lines;
};
#define SLANG_RUN_OFFSETS(r) ((size_t*)((r) + 1))
#define SLANG_RUN_TEXT(r)    ((char*)(SLANG_RUN_OFFSETS(r) + (r)->lines))

struct slang_include_cache_entry
{
   struct slang_include_cache_entry *next;
   uint8_t             *data;
   int64_t              len;
   slang_include_ptr_t  run[2];   /* slang_include_run: the whole expansion,
                                     and the pragma-only one a caller after
                                     '#pragma' metadata asks for */
   uint32_t             hash;     /* of path */
   bool                 cr;       /* has a carriage return somewhere */
   char                 path[1];
};

struct slang_include_cache
{
   slang_include_ptr_t head;      /* slang_include_cache_entry */
   retro_atomic_int_t  refs;      /* of one made by _new() */
};

static void slang_include_cache_free(struct slang_include_cache *cache)
{
   struct slang_include_cache_entry *e = (struct slang_include_cache_entry*)
      slang_include_ptr_load(&cache->head);
   while (e)
   {
      struct slang_include_cache_entry *next = e->next;
      free(slang_include_ptr_load(&e->run[0]));
      free(slang_include_ptr_load(&e->run[1]));
      free(e->data);
      free(e);
      e = next;
   }
}

/* The entry of @path, or NULL; its hash and length either way */
static struct slang_include_cache_entry *slang_include_cache_find(
      struct slang_include_cache *cache, const char *path,
      uint32_t *hash, size_t *path_len)
{
   struct slang_include_cache_entry *e;
   const char *s;
   uint32_t    h = 2166136261u;

   for (s = path; *s; s++)
      h      = (h ^ (uint8_t)*s) * 16777619u;
   *hash     = h;
   *path_len = (size_t)(s - path);

   for (e = (struct slang_include_cache_entry*)
         slang_include_ptr_load(&cache->head); e; e = e->next)
      if (e->hash == h && !strcmp(e->path, path))
         return e;
   return NULL;
}

/* The entry of @path, read now unless it is there; NULL when it cannot
 * be.  Its bytes are read-only from here: the line scanner works in
 * spans over them. */
static struct slang_include_cache_entry *slang_include_cache_get(
      struct slang_include_cache *cache, const char *path)
{
   struct slang_include_cache_entry *e, *head;
   size_t      path_len;
   uint32_t    hash;

   if ((e = slang_include_cache_find(cache, path, &hash, &path_len)))
      return e;

   if (!(e = (struct slang_include_cache_entry*)malloc(sizeof(*e) + path_len)))
      return NULL;
   e->data = NULL;
   e->len  = 0;
   if (!video_shader_source_read(path, (char**)&e->data, &e->len))
   {
      free(e);
      return NULL;
   }
   e->hash = hash;
   e->cr   = e->len > 0 && memchr(e->data, '\r', (size_t)e->len);
   slang_include_ptr_init(&e->run[0]);
   slang_include_ptr_init(&e->run[1]);
   memcpy(e->path, path, path_len + 1);
   /* A line ends at a NUL inside it: the rest of it is blank */
   if (e->len > 0)
   {
      uint8_t *p   = e->data;
      uint8_t *end = e->data + e->len;
      while ((p = (uint8_t*)memchr(p, '\0', (size_t)(end - p))))
         while (p < end && *p != '\n')
            *p++ = ' ';
   }
   do
   {
      head    = (struct slang_include_cache_entry*)
         slang_include_ptr_load(&cache->head);
      e->next = head;
   } while (!slang_include_ptr_cas(&cache->head, head, e));
   return e;
}

/* Keeps the lines @buf holds from @line, at @from in its text, on, as
 * one of @e's runs.  Not kept is only slower, never wrong. */
static void slang_include_cache_keep(struct slang_include_cache_entry *e,
      bool pragmas_only, const struct shader_line_buf *buf, size_t from,
      size_t line)
{
   size_t i;
   size_t lines = buf->num_lines - line;
   size_t len   = buf->len - from;
   struct slang_include_run *r = (struct slang_include_run*)
      malloc(sizeof(*r) + lines * sizeof(size_t) + len);
   if (!r)
      return;
   r->len   = len;
   r->lines = lines;
   for (i = 0; i < lines; i++)
      SLANG_RUN_OFFSETS(r)[i] = buf->line_offsets[line + i] - from;
   memcpy(SLANG_RUN_TEXT(r), buf->data + from, len);
   if (!slang_include_ptr_cas(&e->run[pragmas_only ? 1 : 0], NULL, r))
      free(r);
}

static bool glslang_read_shader_file_internal(const char *path,
      struct shader_line_buf *output, bool root_file, bool is_optional,
      struct slang_include_cache *cache, bool pragmas_only);

void *glslang_include_cache_new(void)
{
   struct slang_include_cache *cache = (struct slang_include_cache*)
         malloc(sizeof(*cache));
   if (cache)
   {
      slang_include_ptr_init(&cache->head);
      retro_atomic_int_init(&cache->refs, 1);
   }
   return (void*)cache;
}

void *glslang_include_cache_ref(void *cache)
{
   if (cache)
      retro_atomic_fetch_add_int(
            &((struct slang_include_cache*)cache)->refs, 1);
   return cache;
}

void glslang_include_cache_free(void *cache)
{
   if (     !cache
         || retro_atomic_fetch_add_int(
            &((struct slang_include_cache*)cache)->refs, -1) != 1)
      return;
   slang_include_cache_free((struct slang_include_cache*)cache);
   free(cache);
}

const char *glslang_include_cache_text(void *cache, const char *path,
      size_t *len)
{
   uint32_t hash;
   size_t path_len;
   struct slang_include_cache_entry *e = cache
      ? slang_include_cache_find((struct slang_include_cache*)cache, path,
            &hash, &path_len) : NULL;
   if (!e)
      return NULL;
   *len = (size_t)e->len;
   return (const char*)e->data;
}

bool glslang_read_shader_file_cached(const char *path,
      struct shader_line_buf *output, bool root_file, bool is_optional,
      void *cache)
{
   /* A caller-owned cache spans however many root expansions the
    * caller wants; without one, fall back to a cache scoped to this
    * single expansion. */
   if (cache)
      return glslang_read_shader_file_internal(path, output, root_file,
            is_optional, (struct slang_include_cache*)cache, false);
   return glslang_read_shader_file(path, output, root_file, is_optional);
}

bool glslang_read_shader_file(const char *path,
      struct shader_line_buf *output, bool root_file, bool is_optional)
{
   /* Only a root read owns a cache; a nested one is already inside a
    * root's expansion and is handed that root's cache. */
   struct slang_include_cache cache;
   bool ret;
   slang_include_ptr_init(&cache.head);
   ret = glslang_read_shader_file_internal(path, output, root_file,
         is_optional, &cache, false);
   slang_include_cache_free(&cache);
   return ret;
}

bool glslang_read_shader_pragmas_cached(const char *path,
      struct shader_line_buf *output, void *cache)
{
   if (cache)
      return glslang_read_shader_file_internal(path, output, true, false,
            (struct slang_include_cache*)cache, true);
   {
      struct slang_include_cache own;
      bool ret;
      slang_include_ptr_init(&own.head);
      ret = glslang_read_shader_file_internal(path, output, true, false,
            &own, true);
      slang_include_cache_free(&own);
      return ret;
   }
}

void glslang_last_pass_init(const struct video_shader *shader,
      void *cache, struct glslang_last_pass *state)
{
   size_t k;
   const struct video_shader_pass *pass;
   struct shader_line_buf lines;
   void *own = NULL;
   bool scaled;
   memset(state, 0, sizeof(*state));
   if (!shader || !shader->passes)
      return;
   state->index = shader->passes - 1;
   pass = &shader->pass[state->index];
   /* Without a scale the last pass draws at the viewport and takes no
    * format, but may still read its own feedback. */
   scaled = (pass->fbo.flags & FBO_SCALE_FLAG_VALID) != 0;
   state->needs_target = true;
   if (scaled && !GFX_FBO_SCALE_IS_VIEWPORT(&pass->fbo))
      return;
   if (!cache && !(cache = own = glslang_include_cache_new()))
      return;
   strlcpy(state->name, pass->alias, sizeof(state->name));
   if (!shader_line_buf_init(&lines))
      goto end;
   if (!glslang_read_shader_pragmas_cached(pass->source.path, &lines, cache))
   {
      shader_line_buf_free(&lines);
      goto end;
   }
   state->needs_target = false;
   for (k = 0; k < lines.num_lines; k++)
   {
      const char *line = shader_line_buf_get(&lines, k);
      if (!line)
         continue;
      if (scaled && !memcmp(line, "#pragma format ", sizeof("#pragma format ") - 1))
         state->needs_target = true;
      if (!state->name[0]
            && !memcmp(line, "#pragma name ", sizeof("#pragma name ") - 1))
      {
         const char *name = line + sizeof("#pragma name ") - 1;
         while (*name == ' ' || *name == '\t')
            name++;
         strlcpy(state->name, name, sizeof(state->name));
      }
   }
   shader_line_buf_free(&lines);
   state->inspect_feedback = !state->needs_target;
end:
   glslang_include_cache_free(own);
}

static bool glslang_read_shader_file_internal(const char *path,
      struct shader_line_buf *output, bool root_file, bool is_optional,
      struct slang_include_cache *cache, bool pragmas_only)
{
   /* Off the frame: this function recurses once per level of include
    * nesting, and three PATH_MAX_LENGTH arrays cost every level six
    * kilobytes of stack. On the heap they cost the same per level but
    * unwind with it, and the frame that holds them is a few hundred
    * bytes rather than past what this tree allows. */
   struct glslang_scratch
   {
      char tmp[PATH_MAX_LENGTH];
      char line_suffix[PATH_MAX_LENGTH]; /* precomputed: " \"basename\"" */
      char include_path[PATH_MAX_LENGTH];
   } *scratch = NULL;
   char *tmp;
   char *line_suffix;
   size_t line_suffix_len = 0;
   const char *basename      = NULL;
   struct slang_include_cache_entry *entry;
   bool    ret               = false;
   /* Scratch for the rare line carrying an interior \r; sized to the
    * longest such line seen, not to the file. */
   char   *cr_scratch        = NULL;
   size_t  cr_scratch_cap    = 0;
   /* Where this file's lines start in @output, so the run it produces
    * can be handed to the cache once it is complete. */
   size_t  cap_len           = 0;
   size_t  cap_lines         = 0;
   bool    nested            = false;

   /* Sanity check */
   if (!path || path[0] == '\0' || !output)
      return false;

   basename = video_shader_source_ident_name(path);

   if (!basename || basename[0] == '\0')
      return false;

   /* An include expands to the same lines wherever it appears: the
    * '#line' directive that returns to the parent's position is
    * written by the parent after the call below, and nothing else
    * here reads the parent.  So the first expansion of a file that
    * includes nothing itself is captured, and every later one is a
    * copy of it.  A file that does include is left out: its run is
    * mostly the runs of the leaves below it, which are captured on
    * their own, and holding a second copy of them costs far more
    * memory than the scan it would save.  A copy needs none of the
    * scratch below, so the cache is asked before it is allocated. */
   if (!(entry = slang_include_cache_get(cache, path)))
   {
      if (!is_optional)
         RARCH_ERR("[Slang] Failed to open shader file: \"%s\".\n", path);
      return false;
   }
   if (!root_file)
   {
      const struct slang_include_run *run = (const struct slang_include_run*)
         slang_include_ptr_load(&entry->run[pragmas_only ? 1 : 0]);
      if (run)
         return shader_line_buf_append_block(output, SLANG_RUN_TEXT(run),
               run->len, SLANG_RUN_OFFSETS(run), run->lines);
      cap_len   = output->len;
      cap_lines = output->num_lines;
   }

   if (!(scratch = (struct glslang_scratch*)malloc(sizeof(*scratch))))
      return false;

   tmp         = scratch->tmp;
   line_suffix = scratch->line_suffix;
   tmp[0]      = '\0';

   /* Precompute the #line directive suffix: ' "basename"'
    * so the inner loop only needs to write the line number. */
   line_suffix_len = (size_t)snprintf(line_suffix, PATH_MAX_LENGTH,
         " \"%s\"", basename);

   if (entry->len <= 0)
      goto cleanup;

   /* The file is scanned as spans over the buffer, which is never
    * written to: no terminator is planted at buf_len, and no line is
    * compacted in place.  That keeps this function usable on memory
    * the include cache owns and lends out read-only, so a cache hit
    * hands over the bytes themselves rather than a private copy of
    * the whole file.
    *
    * Line ends are found with memchr() and \r is handled without
    * copying in the two cases that cover real files - no \r at all,
    * or a single trailing one from CRLF - by simply shortening the
    * span.  Only a line with an interior \r is compacted, into a
    * scratch buffer sized to that one line, preserving the previous
    * behaviour of stripping every \r wherever it sits. */
   {
      const char *cursor    = (const char*)entry->data;
      const char *buf_end   = cursor + entry->len;
      size_t line_idx       = 0;
      size_t line_len       = 0;
      bool first_line       = true;

      /* If this is the 'parent' shader file and a slang file,
       * ensure that first line is a 'VERSION' string */
      bool check_version = root_file
            && video_shader_source_ident_is_slang(path);

      while (cursor < buf_end)
      {
         const char *line_start;
         const char *next;
         const char *raw_end;
         const char *nl;
         const char *cr;
         size_t cur_line_len;

         nl      = (const char*)memchr(cursor, '\n',
               (size_t)(buf_end - cursor));
         raw_end = nl ? nl : buf_end;
         next    = nl ? nl + 1 : buf_end;

         line_start   = cursor;
         cur_line_len = (size_t)(raw_end - cursor);

         if (     entry->cr
               && (cr = (const char*)memchr(cursor, '\r', cur_line_len)))
         {
            if (cr == raw_end - 1)
               cur_line_len--;       /* trailing CRLF: shorten the span */
            else
            {
               /* Interior \r: compact this one line into scratch. */
               const char *rd;
               char *wr;
               if (cur_line_len > cr_scratch_cap)
               {
                  char *grown = (char*)realloc(cr_scratch, cur_line_len);
                  if (!grown)
                     goto cleanup;
                  cr_scratch     = grown;
                  cr_scratch_cap = cur_line_len;
               }
               wr = cr_scratch;
               for (rd = cursor; rd < raw_end; rd++)
                  if (*rd != '\r')
                     *wr++ = *rd;
               line_start   = cr_scratch;
               cur_line_len = (size_t)(wr - cr_scratch);
            }
         }

         if (first_line)
         {
            size_t line_len = 0;
            first_line      = false;

            if (check_version)
            {
               if (     cur_line_len < sizeof("#version ")-1
                     || memcmp("#version ", line_start,
                           sizeof("#version ")-1))
               {
                  RARCH_ERR("[Slang] First line of the shader must contain a valid "
                        "#version string.\n");
                  goto cleanup;
               }

               if (!pragmas_only)
               {
                  if (!shader_line_buf_append(output, line_start,
                           cur_line_len))
                     goto cleanup;

                  /* Allows us to use #line to make dealing with shader
                   * errors easier. */
                  if (!shader_line_buf_append(output,
                        _ext_line_directive, EXT_LINE_DIRECTIVE_LEN))
                     goto cleanup;

                  if (!emit_feature_defines(output))
                     goto cleanup;

                  line_len = build_line_directive(tmp, PATH_MAX_LENGTH,
                        2u, line_suffix, line_suffix_len);
                  if (!shader_line_buf_append(output, tmp, line_len))
                     goto cleanup;
               }

               /* Advance past this line in the real buffer */
               cursor = next;
               line_idx++;
               continue;
            }

            /* Non-root or non-slang: emit feature defines + #line once */
            if (!pragmas_only)
            {
               if (!emit_feature_defines(output))
                  goto cleanup;

               line_len = build_line_directive(tmp, PATH_MAX_LENGTH,
                     root_file ? 2u : 1u, line_suffix, line_suffix_len);
               if (!shader_line_buf_append(output, tmp, line_len))
                  goto cleanup;
            }
         }

         /* Skip line 0 (the #version line) for root slang files —
          * already handled above */
         if (root_file && check_version && line_idx == 0)
         {
            cursor = next;
            line_idx++;
            continue;
         }

         /* Process the line */
         {
            bool include_optional = (cur_line_len >= sizeof("#pragma include_optional ")-1)
                  && !memcmp("#pragma include_optional ", line_start,
                        sizeof("#pragma include_optional ")-1);

            if (  ((cur_line_len >= sizeof("#include ")-1)
                  && !memcmp("#include ", line_start, sizeof("#include ")-1))
                  || include_optional)
            {
               char *include_path = scratch->include_path;
               if (   !slang_get_include_file(line_start, cur_line_len,
                           tmp, PATH_MAX_LENGTH)
                   || tmp[0] == '\0')
               {
                  RARCH_ERR("[Slang] Invalid include statement \"%.*s\".\n",
                        (int)cur_line_len, line_start);
                  goto cleanup;
               }

               include_path[0] = '\0';
               if (!video_shader_source_resolve(path, tmp,
                        include_path, PATH_MAX_LENGTH))
               {
                  RARCH_ERR("[Slang] Could not resolve include \"%s\".\n",
                        tmp);
                  goto cleanup;
               }

               nested = true;
               if (!glslang_read_shader_file_internal(include_path, output,
                     false, include_optional, cache, pragmas_only))
               {
                  if (!include_optional)
                     goto cleanup;
                  RARCH_DBG("[Slang] Optional include not found \"%s\".\n",
                        include_path);
               }

               if (!pragmas_only)
               {
                  line_len = build_line_directive(tmp, PATH_MAX_LENGTH,
                        (unsigned)(line_idx + 1), line_suffix,
                        line_suffix_len);
                  if (!shader_line_buf_append(output, tmp, line_len))
                     goto cleanup;
               }
            }
            else if (  ((cur_line_len >= sizeof("#endif")-1)
                     && !memcmp("#endif", line_start, sizeof("#endif")-1))
                    || ((cur_line_len >= sizeof("#pragma")-1)
                     && !memcmp("#pragma", line_start, sizeof("#pragma")-1)))
            {
               bool is_pragma = (cur_line_len >= sizeof("#pragma")-1)
                     && !memcmp("#pragma", line_start, sizeof("#pragma")-1);
               if (!pragmas_only || is_pragma)
                  if (!shader_line_buf_append(output, line_start,
                           cur_line_len))
                     goto cleanup;
               if (!pragmas_only)
               {
                  line_len = build_line_directive(tmp, PATH_MAX_LENGTH,
                        (unsigned)(line_idx + 2), line_suffix,
                        line_suffix_len);
                  if (!shader_line_buf_append(output, tmp, line_len))
                     goto cleanup;
               }
            }
            else if (!pragmas_only)
            {
               if (!shader_line_buf_append(output, line_start, cur_line_len))
                  goto cleanup;
            }

            cursor = next;
            line_idx++;
            continue;
         }

         goto cleanup;
      }
   }

   ret = true;

cleanup:
   free(scratch);
   /* A file that includes others is captured in pragma-only form as
    * well: its run there is a handful of lines rather than the runs of
    * everything beneath it, so the memory that rules the full form out
    * is not at stake. */
   if (ret && !root_file && (pragmas_only || !nested))
      slang_include_cache_keep(entry, pragmas_only, output, cap_len,
            cap_lines);

   free(cr_scratch);
   return ret;
}

/* -------------------------------------------------------------------
 * Format helpers
 * ------------------------------------------------------------------- */

const char *glslang_format_to_string(enum glslang_format fmt)
{
   static const char *glslang_formats[] = {
      "UNKNOWN",

      "R8_UNORM",
      "R8_UINT",
      "R8_SINT",
      "R8G8_UNORM",
      "R8G8_UINT",
      "R8G8_SINT",
      "R8G8B8A8_UNORM",
      "R8G8B8A8_UINT",
      "R8G8B8A8_SINT",
      "R8G8B8A8_SRGB",

      "A2B10G10R10_UNORM_PACK32",
      "A2B10G10R10_UINT_PACK32",

      "R16_UINT",
      "R16_SINT",
      "R16_SFLOAT",
      "R16G16_UINT",
      "R16G16_SINT",
      "R16G16_SFLOAT",
      "R16G16B16A16_UINT",
      "R16G16B16A16_SINT",
      "R16G16B16A16_SFLOAT",

      "R32_UINT",
      "R32_SINT",
      "R32_SFLOAT",
      "R32G32_UINT",
      "R32G32_SINT",
      "R32G32_SFLOAT",
      "R32G32B32A32_UINT",
      "R32G32B32A32_SINT",
      "R32G32B32A32_SFLOAT",
   };
   if ((unsigned)fmt >= sizeof(glslang_formats) / sizeof(glslang_formats[0]))
      return glslang_formats[0]; /* "UNKNOWN" */
   return glslang_formats[fmt];
}

enum glslang_format glslang_find_format(const char *fmt)
{
#undef FMT
#define FMT(x) do { \
   static const char s[] = #x; \
   if (memcmp(fmt, s, sizeof(s) - 1) == 0 && fmt[sizeof(s) - 1] == '\0') \
      return SLANG_FORMAT_ ## x; \
} while(0)

   switch (fmt[0])
   {
      case 'R':
         switch (fmt[1])
         {
            case '8':
               if (fmt[2] == '_')
               {
                  FMT(R8_UNORM);
                  FMT(R8_UINT);
                  FMT(R8_SINT);
               }
               else /* R8G8... */
               {
                  if (fmt[4] == '_') /* R8G8_xxx */
                  {
                     FMT(R8G8_UNORM);
                     FMT(R8G8_UINT);
                     FMT(R8G8_SINT);
                  }
                  else /* R8G8B8A8_xxx */
                  {
                     FMT(R8G8B8A8_UNORM);
                     FMT(R8G8B8A8_UINT);
                     FMT(R8G8B8A8_SINT);
                     FMT(R8G8B8A8_SRGB);
                  }
               }
               break;
            case '1': /* R16... */
               if (fmt[3] == '_')
               {
                  FMT(R16_UINT);
                  FMT(R16_SINT);
                  FMT(R16_SFLOAT);
               }
               else /* R16G16... */
               {
                  if (fmt[6] == '_') /* R16G16_xxx */
                  {
                     FMT(R16G16_UINT);
                     FMT(R16G16_SINT);
                     FMT(R16G16_SFLOAT);
                  }
                  else /* R16G16B16A16_xxx */
                  {
                     FMT(R16G16B16A16_UINT);
                     FMT(R16G16B16A16_SINT);
                     FMT(R16G16B16A16_SFLOAT);
                  }
               }
               break;
            case '3': /* R32... */
               if (fmt[3] == '_')
               {
                  FMT(R32_UINT);
                  FMT(R32_SINT);
                  FMT(R32_SFLOAT);
               }
               else
               {
                  if (fmt[6] == '_') /* R32G32_xxx */
                  {
                     FMT(R32G32_UINT);
                     FMT(R32G32_SINT);
                     FMT(R32G32_SFLOAT);
                  }
                  else /* R32G32B32A32_xxx */
                  {
                     FMT(R32G32B32A32_UINT);
                     FMT(R32G32B32A32_SINT);
                     FMT(R32G32B32A32_SFLOAT);
                  }
               }
               break;
         }
         break;
      case 'A': /* A2B10G10R10... */
         FMT(A2B10G10R10_UNORM_PACK32);
         FMT(A2B10G10R10_UINT_PACK32);
         break;
   }
   return SLANG_FORMAT_UNKNOWN;
}

unsigned glslang_num_miplevels(unsigned width, unsigned height)
{
   unsigned size = MAX(width, height);
   if (!size)
      return 0;
   /* One more level than the index of the highest set bit. */
   return compat_highbit_u32((uint32_t)size) + 1u;
}

/* Lines @from to @to of @lines at @dst, each ended by a newline; where
 * they end.  They lie one after another in the buffer, a NUL after
 * each, so a run of them is one copy. */
static char *stage_source_put(char *dst, const struct shader_line_buf *lines,
      size_t from, size_t to)
{
   size_t i;
   size_t at  = lines->line_offsets[from];
   size_t end = to < lines->num_lines ? lines->line_offsets[to] : lines->len;
   memcpy(dst, lines->data + at, end - at);
   for (i = from + 1; i < to; i++)
      dst[lines->line_offsets[i] - at - 1] = '\n';
   dst += end - at;
   dst[-1] = '\n';
   return dst;
}

char *glslang_build_stage_source(
      const struct shader_line_buf *lines, const char *stage)
{
   size_t i, n, from = 0;
   char  *out, *dst;
   bool   active = true;

   if (!lines || !(n = lines->num_lines))
      return (char*)calloc(1, 1);

   /* lines->len counts every line and its end: nothing here is longer */
   if (!(out = (char*)malloc(lines->len + 1)))
      return NULL;
   dst = out;

   /* The version header, line 0, is in every stage; lines from @from on
    * wait to be copied while @active */
   for (i = 1; i < n; i++)
   {
      const char *line = shader_line_buf_get(lines, i);
      bool        now  = active;
      if (line[0] != '#' || memcmp(line, "#pragma ", sizeof("#pragma ")-1))
         continue;
      if (!memcmp(line, "#pragma stage ", sizeof("#pragma stage ")-1))
      {
         if (stage && *stage)
            now = !strcmp(line + sizeof("#pragma stage ")-1, stage);
      }
      else if (memcmp(line, "#pragma name ", sizeof("#pragma name ")-1)
            && memcmp(line, "#pragma format ", sizeof("#pragma format ")-1))
         continue;
      /* this line goes in no stage */
      if (active && from < i)
         dst  = stage_source_put(dst, lines, from, i);
      from    = i + 1;
      active  = now;
   }
   if (active && from < n)
      dst  = stage_source_put(dst, lines, from, n);
   *dst = '\0';
   return out;
}
