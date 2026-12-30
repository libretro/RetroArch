/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (config_file.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>

#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <compat/posix_string.h>
#include <compat/msvc.h>
#include <compat/intrinsics.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include <retro_math.h>
#include <string/rstrtod.h>

#define MAX_INCLUDE_DEPTH 16

/* All file access goes through this interface - the parser core
 * performs no file I/O of its own (no streams/file_stream.h, no
 * fopen): bytes are handed in, or fetched through the registered
 * implementation, the way the codecs under formats/ consume
 * caller-supplied data.  See the contract in config_file.h.
 *
 * Written once at startup before config-touching threads exist,
 * read-only afterwards. */
static const config_file_io_t *config_file_io_default = NULL;

void config_file_set_io_default(const config_file_io_t *io)
{
   config_file_io_default = io;
}

const config_file_io_t *config_file_get_io_default(void)
{
   return config_file_io_default;
}

struct config_include_path
{
   const char *path;
   size_t len;
};

struct config_include_list
{
   struct config_include_list *next;
   const char *path;
   uint16_t len; /* Zero means the first path length did not fit. */
   uint8_t used;
   uint8_t cap;
   /* Additional config_include_path records follow this header. */
};

/* C-locale isgraph(): true for 0x21..0x7e, i.e. printable ASCII
 * that is not a space.  The ctype.h isgraph() this replaces is
 * locale-sensitive: a frontend that calls setlocale() (menu
 * localization does) changes which bytes the parser accepts as
 * key/value characters, so the same config could parse differently
 * depending on when it is loaded.  The explicit range pins the
 * grammar to what the C locale always accepted and drops the
 * per-byte __ctype_b table load from the two hottest scan loops. */
#define CONFIG_FILE_ISGRAPH(c) ((unsigned char)((unsigned char)(c) - 0x21) < 0x5e)

static INLINE uint32_t config_hash_word(uint32_t h, const char *s)
{
   uint32_t k;
   memcpy(&k, s, 4);
   k *= 0xcc9e2d51u;
   k  = (k << 15) | (k >> 17);
   k *= 0x1b873593u;
   h ^= k;
   h  = (h << 13) | (h >> 19);
   return h * 5 + 0xe6546b64u;
}

/* In-process hash over bounded, alignment-safe word loads. */
static uint32_t config_hash_span(const char *s, size_t _len)
{
   uint32_t k;
   uint32_t h = 0x811c9dc5u ^ (uint32_t)_len;
   /* Process pairs to overlap the independent word mixes. */
   while (_len >= 8)
   {
      h     = config_hash_word(h, s);
      h     = config_hash_word(h, s + 4);
      s    += 8;
      _len -= 8;
   }
   if (_len >= 4)
   {
      h     = config_hash_word(h, s);
      s    += 4;
      _len -= 4;
   }
   if (_len)
   {
      /* Pack the tail low byte first. A variable-size memcpy here
       * can spill k to the stack and loop even for 1-3 bytes. */
      k = (unsigned char)s[0];
      if (_len >= 2)
         k |= (uint32_t)(unsigned char)s[1] << 8;
      if (_len == 3)
         k |= (uint32_t)(unsigned char)s[2] << 16;
      k *= 0xcc9e2d51u;
      k  = (k << 15) | (k >> 17);
      k *= 0x1b873593u;
      h ^= k;
   }
   h ^= h >> 16;
   h *= 0x85ebca6bu;
   h ^= h >> 13;
   h *= 0xc2b2ae35u;
   h ^= h >> 16;
   return (h ? h : 1);
}

/* Internal parse option: entries borrow key/value strings from the
 * buffer being parsed instead of copying them out.  Entries may retain
 * pointers only when the conf owns that buffer for its whole lifetime (adopted via
 * config_file_adopt_buffer) - the load paths qualify, the public
 * from_string (caller-owned buffer) and the streaming window
 * (slides) do not. */
#define CONFIG_FILE_PARSE_BORROW (1 << 0)
/* A complete stream window can still be followed by more packets. */
#define CONFIG_FILE_PARSE_MORE   (1 << 1)
/* The stream owns one final line and will never reuse it. */
#define CONFIG_FILE_PARSE_FINAL  (1 << 2)
/* Short pushes rarely contain enough lines to repay a separate scan. */
#define CONFIG_FILE_PARSE_SHORT  (1 << 3)

/* Shared storage for borrowed empty values: flagged VAL_BORROWED so
 * it is never freed, and never written through (see the read-only
 * contract on CONF_ENTRY_FLG_* in config_file.h). */
static char config_file_empty_value[1] = "";

/* Cache a strlen into a uint16_t length field, storing 0 ("not
 * known", readers fall back to strlen) for anything that would not
 * fit.  Config strings are keys and values, not documents, so the
 * clamp is unreachable in practice - but a shader preset or a very
 * long path must not be silently mis-measured. */
static uint16_t config_file_cache_len(size_t _len)
{
   return (_len > 0xffff) ? 0 : (uint16_t)_len;
}

/* Take ownership of a text buffer entries will borrow from.
 * Returns false on allocation failure - the caller then parses
 * without BORROW and frees the buffer itself as before. */
static bool config_file_adopt_buffer(config_file_t *conf,
      char *buf, const config_file_io_t *io)
{
   struct config_file_owned_buf *node = (struct config_file_owned_buf*)
         malloc(sizeof(*node));
   if (!node)
      return false;
   node->data      = buf;
   node->io        = io;
   node->next      = conf->owned_bufs;
   conf->owned_bufs = node;
   return true;
}

/* Bump-allocate an entry struct from the conf's pool, growing the
 * block chain as needed.  'hint' sizes the first block (an entry
 * count estimate from the buffer length); later blocks double up to
 * a cap.  Falls back to NULL on OOM - the caller then takes the
 * plain-malloc path, so allocation failure only loses the pooling,
 * not the entry. */
static struct config_entry_list *config_file_entry_pool_grow(
      config_file_t *conf, size_t hint, size_t len, size_t offset)
{
   struct config_file_entry_pool *blk = conf->entry_pool;
   size_t cap = hint;
   if (blk)
   {
      cap = blk->cap * 2;
      if (cap > 1024)
         cap = 1024;
      /* Short lines can exhaust the initial estimate. Avoid a
       * full doubling for the last few lines. The length may be
       * unknown or understated, so it only limits growth. */
      if (offset < len && (len - offset) / 8 < cap)
         cap = 1 + (len - offset) / 8;
   }
   if (!cap)
      cap = 16;
   else if (cap < 4)
      cap = 4;
   blk = (struct config_file_entry_pool*)malloc(
         sizeof(*blk) + (cap - 1) * sizeof(struct config_entry_list));
   if (!blk)
      return NULL;
   blk->used        = 0;
   blk->cap         = cap;
   blk->next        = conf->entry_pool;
   conf->entry_pool = blk;
   return &blk->slab[blk->used++];
}

static INLINE struct config_entry_list *config_file_entry_pool_alloc(
      config_file_t *conf, size_t hint, size_t len, size_t offset)
{
   struct config_file_entry_pool *blk = conf->entry_pool;
   if (!blk || blk->used == blk->cap)
      return config_file_entry_pool_grow(conf, hint, len, offset);
   return &blk->slab[blk->used++];
}

/* Give back the most recent pool allocation (parse rejected the
 * line).  Only ever called for the entry handed out last, so a
 * bump-down is exact. */
static void config_file_entry_pool_unwind(config_file_t *conf)
{
   if (conf->entry_pool && conf->entry_pool->used)
      conf->entry_pool->used--;
}

static void config_file_free_pool(config_file_t *conf)
{
   struct config_file_entry_pool *blk = conf->entry_pool;
   while (blk)
   {
      struct config_file_entry_pool *hold = blk;
      blk = blk->next;
      free(hold);
   }
   conf->entry_pool = NULL;
}

static void config_file_free_owned(config_file_t *conf)
{
   struct config_file_owned_buf *b = conf->owned_bufs;
   while (b)
   {
      struct config_file_owned_buf *hold = b;
      b = b->next;
      if (hold->io)
         hold->io->free_file(hold->data, hold->io->ud);
      else
         free(hold->data);
      free(hold);
   }
   conf->owned_bufs = NULL;
}

/* NUL-terminated paths follow the header in directive order. */
struct config_reference_paths
{
   size_t used;
   size_t capacity;
};

/* A parse owns its scratch storage. Nested includes get their own
 * storage so they cannot overwrite a live parent path or map. */
struct config_parse_scratch
{
   char *path;
   struct config_index *map;
   char *window; /* transferable storage for one final stream line */
};

static void config_file_initialize_with_map(config_file_t *conf,
      struct config_index *map);

static void config_parse_scratch_free(struct config_parse_scratch *scratch)
{
   free(scratch->path);
   free(scratch->map);
   scratch->map = NULL;
}

/* Forward declaration */
static bool config_file_parse_line(config_file_t *conf,
      struct config_entry_list *list, char *line, config_file_cb_t *cb,
      uint32_t *khash, unsigned p_opts, const char *end,
      char *comment, struct config_parse_scratch *scratch);

/* Sorting for a dump collects the serialisable entries into a
 * pointer array and merges that, rather than threading a merge sort
 * through the nodes.  Two reasons, in order of importance:
 *
 * conf->entries is left exactly as the caller had it.  The old
 * linked merge sort assigned its result back, so writing a config
 * with sort=true silently reordered the live in-memory list - and
 * left it in an order unrelated to the entry pool's layout, so every
 * later traversal of that config chased pointers across the pool.  A
 * plain dump of a 20k-entry config measures ~40% faster for no
 * longer having been scrambled by an earlier sorted one.
 *
 * And the sortable metadata is dense: 8 bytes per entry, ~24 KiB for
 * a 3000-entry config, against a node walk that touches a 32-byte
 * struct per comparison.  qsort() was tried here and lost to this by
 * about a quarter at 3000 entries; an indirect call per comparison
 * and byte-wise element swaps are a poor trade for 8-byte elements.
 *
 * The bottom-up merge copies only the right run, which never
 * exceeds half the entry count. Stability matters: duplicate keys
 * are legal and the topmost wins on reload. */
/* Set by the sample test to exercise the zero-allocation fallback
 * below, which otherwise runs only when malloc() fails.  Compiled
 * out of every normal build. */
#ifdef CONFIG_FILE_TEST_HOOKS
bool config_file_force_linked_sort = false;
#define CONFIG_FILE_SORT_ARRAY_OK (!config_file_force_linked_sort)
#else
#define CONFIG_FILE_SORT_ARRAY_OK 1
#endif

static int config_file_sort_cmp(const struct config_entry_list *a,
      const struct config_entry_list *b)
{
   /* The in-place sort below runs over the whole list, keyless
    * parser nodes included; they sort first and are not written. */
   if (!a->key)
      return b->key ? -1 : 0;
   if (!b->key)
      return 1;
   return strcasecmp(a->key, b->key);
}

/* Zero-allocation fallback for when the pointer array cannot be had.
 * Bottom-up merge over the list's own next pointers, so a save under
 * memory pressure still succeeds rather than reporting failure and
 * leaving the config unwritten.
 *
 * The cost is the one the array exists to avoid: the live list comes
 * back reordered, in an order unrelated to the entry pool. It at
 * least comes back *consistent* - master's version assigned the
 * sorted head to conf->entries and left conf->tail pointing into the
 * middle of it, so a later config_file_load_file() through the same
 * conf spliced onto a mid-list node and dropped everything after
 * it. Both trackers are rebased here. */
static struct config_entry_list *config_file_sort_list_in_place(
      struct config_entry_list *head, struct config_entry_list **tail_out)
{
   size_t width;

   for (width = 1; ; width *= 2)
   {
      struct config_entry_list *p       = head;
      struct config_entry_list *newhead = NULL;
      struct config_entry_list *tail    = NULL;
      size_t merges                     = 0;

      while (p)
      {
         struct config_entry_list *q = p;
         size_t i;
         size_t psize                = 0;
         size_t qsize                = width;

         merges++;
         for (i = 0; i < width && q; i++)
         {
            psize++;
            q = q->next;
         }

         while (psize || (qsize && q))
         {
            struct config_entry_list *e;

            if (!psize)
            {
               e = q;
               q = q->next;
               qsize--;
            }
            else if (!qsize || !q)
            {
               e = p;
               p = p->next;
               psize--;
            }
            /* Strictly-less on the right keeps equal keys in their
             * original order, as the array merge does. */
            else if (config_file_sort_cmp(q, p) < 0)
            {
               e = q;
               q = q->next;
               qsize--;
            }
            else
            {
               e = p;
               p = p->next;
               psize--;
            }

            if (tail)
               tail->next = e;
            else
               newhead    = e;
            tail          = e;
         }
         p = q;
      }

      if (tail)
         tail->next = NULL;
      head          = newhead;

      if (merges <= 1)
      {
         if (tail_out)
            *tail_out = tail;
         return head;
      }
   }
}

#if defined(__GNUC__) || defined(__clang__)
#define CONFIG_FILE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define CONFIG_FILE_NOINLINE __declspec(noinline)
#else
#define CONFIG_FILE_NOINLINE
#endif

#define CONFIG_FILE_SORT_RUN 16

static CONFIG_FILE_NOINLINE void config_file_sort_entries(
      const struct config_entry_list **a, size_t n,
      const struct config_entry_list **b)
{
   size_t width;
   size_t i;

   /* Build stable runs of 16 by insertion first.  It costs a few
    * more comparisons than merging those levels would, and saves
    * four merge passes over the whole array. */
   for (i = 0; i < n; i += CONFIG_FILE_SORT_RUN)
   {
      size_t hi = i + CONFIG_FILE_SORT_RUN < n ? i + CONFIG_FILE_SORT_RUN : n;
      size_t j;
      for (j = i + 1; j < hi; j++)
      {
         const struct config_entry_list *v = a[j];
         size_t k                          = j;
         while (k > i && strcasecmp(a[k - 1]->key, v->key) > 0)
         {
            a[k] = a[k - 1];
            k--;
         }
         a[k] = v;
      }
   }

   for (width = CONFIG_FILE_SORT_RUN; width < n; width *= 2)
   {
      for (i = 0; i + width < n; i += width * 2)
      {
         size_t mid = i + width;
         size_t end = mid + width < n ? mid + width : n;
         size_t l   = mid;
         size_t r   = end - mid;

         if (strcasecmp(a[mid - 1]->key, a[mid]->key) <= 0)
            continue;

         /* Merge backwards so the unread left run stays in place.
          * Take the right entry on ties to keep the left one first. */
         memcpy((void*)b, (const void*)(a + mid), r * sizeof(*b));
         /* Only spend an extra comparison on large runs. Strict
          * separation lets us move the whole right run before the
          * left without reversing the order of equal keys. */
         if (r >= 64 && strcasecmp(a[i]->key, b[r - 1]->key) > 0)
         {
            memmove((void*)(a + i + r), (const void*)(a + i), width * sizeof(*a));
            memcpy((void*)(a + i), (const void*)b, r * sizeof(*a));
            continue;
         }
         while (l > i && r)
         {
            if (strcasecmp(a[l - 1]->key, b[r - 1]->key) > 0)
               a[--end] = a[--l];
            else
               a[--end] = b[--r];
         }
         if (r)
            memcpy((void*)(a + i), (const void*)b, r * sizeof(*b));
      }
   }
}


/* The closing quote of a string literal whose text starts at @s. A
 * quote after an odd run of backslashes is escaped (see
 * config_file_dump_value). A line with every quote escaped was written
 * before values were escaped - a directory ending in a backslash - and
 * its first quote closes it, the backslashes kept as they are. NULL
 * when there is no quote. If unescaping is needed, report the
 * first byte that changes so the prefix is never recopied. */
static char *config_file_literal_end(char *s, char *first, char **escape_start)
{
   char *q = first;
   char *start = NULL;
   while (q)
   {
      char *run = q;
      while (run > s && run[-1] == '\\')
         run--;
      if (q == first)
         start = run;
      if (!((q - run) & 1))
      {
         if (escape_start)
            *escape_start = start;
         return q;
      }
      /* Each immediately following \" is preceded by exactly one
       * backslash. Skip the pair without another search or run count. */
      q++;
      while (*q == '\\' && q[1] == '"')
         q += 2;
      q = strchr(q, '"');
   }
   return first;
}

/* The first run of backslashes is already in place. Keep half,
 * then move each span from one quote up to the next, including
 * half the backslashes that precede that next quote. The closing
 * quote has already been found, so every search has a match. */
static CONFIG_FILE_NOINLINE size_t config_file_literal_escaped(
      char *line, char *quote)
{
   char *start = NULL;
   char *end = config_file_literal_end(line, quote, &start);
   char *out;
   if (!start)
      return (size_t)(quote - line);
   out = start + (quote - start) / 2;
   while (quote != end)
   {
      char *next;
      char *run;
      size_t keep;
      unsigned i;
      /* Adjacent escapes and short spans are cheaper to copy
       * directly. Stop before a backslash so a run stays intact. */
      *out++ = *quote++;
      for (i = 0; i < 8 && *quote != '"' && *quote != '\\'; i++)
         *out++ = *quote++;
      if (*quote == '"')
         continue;
      if (*quote == '\\' && quote[1] == '"')
      {
         quote++;
         continue;
      }
      /* The quote just copied bounds the backwards scan. */
      next = strchr(quote, '"');
      run = next;
      while (run[-1] == '\\')
         run--;
      keep = (size_t)(run - quote) + (size_t)(next - run) / 2;
      memmove(out, quote, keep);
      out += keep;
      quote = next;
   }
   return (size_t)(out - line);
}

/**
 * config_file_strip_comment:
 *
 * The caller supplies the first '#' on this line, or NULL.
 * > If first character is '#', then entire line is
 *   a comment and may correspond to a directive
 *   (command action - e.g. include sub-config file).
 *   In this case, 'str' is set to NUL and the comment
 *   itself (everything after the '#' character) is
 *   returned
 * > If a '#' character is found inside a string literal
 *   value, then it does not correspond to a comment and
 *   is ignored. In this case, 'str' is left untouched
 *   and NULL is returned
 * > If a '#' character is found anywhere else, then the
 *   comment text is a suffix of the input string and
 *   has no programmatic value. In this case, the comment
 *   is removed from the end of 'str' and NULL is returned
 **/
static char *config_file_strip_comment(char *str, char *comment)
{
   if (comment)
   {
      char *literal_start = NULL;

      /* Check whether entire line is a comment
       * > First character == '#' */
      if (str == comment)
      {
         /* Set 'str' to NUL and return comment
          * for processing at a higher level */
         *str = '\0';
         return ++comment;
      }

      literal_start = (char*)memchr(str, '"', (size_t)(comment - str));
      if (literal_start)
      {
         char *quote = strchr(literal_start + 1, '"');
         /* Even the legacy fallback closes at the first quote.
          * Only an escaped quote before '#' can change the answer. */
         if (quote && quote < comment && quote[-1] == '\\')
            quote = config_file_literal_end(literal_start + 1, quote, NULL);
         if (quote && quote > comment)
            return NULL;
      }

      /* If we reach this point, then a comment
       * exists outside of a string literal
       * > Trim the entire comment from the end
       *   of 'str' */
      *comment = '\0';
   }

   return NULL;
}

/* A high bit marks a byte above 0x7f, below 0x21 after subtraction,
 * or equal to 0x7f after addition. Carries and borrows can affect
 * higher bytes only after a lower byte has failed. On little-endian
 * hosts the lowest set bit therefore identifies the first delimiter.
 * Elsewhere finish the mixed word with the scalar scan, also used
 * when there is no known newline boundary. */
static INLINE char *config_file_graph_end(char *line, const char *end,
      bool value)
{
   /* Values can span many words. Compute their loop bound once,
    * including the readable NUL that replaced the newline. Short
    * keys keep the direct distance check. Both callers pass a
    * constant so the compiler can specialize the loop. */
   size_t remaining = end ? (size_t)(end - line) + 1 : 0;
   const char *stop = line + (remaining - remaining % sizeof(size_t));
   while (value ? line != stop
                : end && (size_t)(end - line) >= sizeof(size_t))
   {
      const size_t ones = (size_t)-1 / 255;
      size_t word;
      memcpy(&word, line, sizeof(word));
      word = (word | (word - ones * 0x21) | (word + ones))
            & (ones * 0x80);
      if (word)
      {
         const size_t one = 1;
         if (*(const unsigned char*)&one)
            return line + compat_ctz_u64(word) / 8;
         break;
      }
      line += sizeof(word);
   }
   while (CONFIG_FILE_ISGRAPH(*line))
      line++;
   return line;
}

/* Extract in place. The caller decides whether the result must
 * outlive the input line. Empty values are valid settings. */
static INLINE char *config_file_extract_value(char *line, size_t *len,
      const char *limit)
{
   size_t n = 0;
   /* The writer puts the opening quote immediately after " = ". */
   if (*line != '"')
   {
      while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n')
         line++;
   }
   if (*line == '"')
   {
      char *end;
      line++;
      end = strchr(line, '"');
      /* A backslash before a closing quote may also be the last
       * separator of a directory saved by an older version. */
      if (end && end > line && end[-1] == '\\')
         n = config_file_literal_escaped(line, end);
      else
         n = end ? (size_t)(end - line) : strlen(line);
   }
   else if (limit && limit - line <= 1)
      n = CONFIG_FILE_ISGRAPH(*line);
   else
      n = (size_t)(config_file_graph_end(line, limit, true) - line);

   line[n] = '\0';
   *len = n;
   return n ? line : config_file_empty_value;
}

/* Each index allocation holds its slots and dimensions. Key text belongs
 * to the indexed entry and survives table growth and include merges. */
static size_t config_index_slot(const struct config_index *map, uint32_t hash,
      const char *key)
{
   size_t i = hash & (map->capacity - 1);
   while (map->buckets[i].hash)
   {
      if (map->buckets[i].hash == hash &&
            (!key || !strcmp(map->buckets[i].entry->key, key)))
         break;
      i = (i + 1) & (map->capacity - 1);
   }
   return i;
}

static bool config_index_reserve(struct config_index **owner, size_t needed)
{
   struct config_index *old = *owner, *map;
   size_t i, cap = old ? old->capacity : 16;
   if (old && needed <= (cap - 1) / 2)
      return true;
   while ((cap - 1) / 2 <= needed)
   {
      if (cap > UINT32_MAX / 2 || cap > SIZE_MAX / sizeof(*map->buckets) / 2)
         return false;
      cap *= 2;
   }
   if (cap > (SIZE_MAX - sizeof(*map)) / sizeof(*map->buckets))
      return false;
   map = (struct config_index*)calloc(1, sizeof(*map) + (cap - 1) * sizeof(*map->buckets));
   if (!map)
      return false;
   map->capacity = cap;
   if (old)
   {
      map->count = old->count;
      for (i = 0; i < old->capacity; i++)
         if (old->buckets[i].hash)
         {
            size_t pos = old->buckets[i].hash & (cap - 1);
            while (map->buckets[pos].hash)
               pos = (pos + 1) & (cap - 1);
            map->buckets[pos] = old->buckets[i];
         }
      free(old);
   }
   *owner = map;
   return true;
}

/* Return true for a new key. Replacing an existing entry never grows the index. */
static bool config_index_put(struct config_index **owner, uint32_t hash,
      struct config_entry_list *entry, bool replace)
{
   struct config_index *map = *owner;
   size_t i;
   if (!map && !config_index_reserve(owner, 1))
      return false;
   map = *owner;
   i = config_index_slot(map, hash, entry->key);
   if (map->buckets[i].hash)
   {
      if (replace)
         map->buckets[i].entry = entry;
      return false;
   }
   if (map->count >= map->capacity / 2)
   {
      if (config_index_reserve(owner, map->count))
      {
         map = *owner;
         i = config_index_slot(map, hash, entry->key);
      }
      else if (map->count + 1 >= map->capacity)
         return false;
   }
   map->buckets[i].hash = hash;
   map->buckets[i].entry = entry;
   map->count++;
   return true;
}

static void config_index_remove(struct config_index *map, size_t hole)
{
   size_t mask = map->capacity - 1;
   size_t i = (hole + 1) & mask;
   while (map->buckets[i].hash)
   {
      size_t home = map->buckets[i].hash & mask;
      if (((i - home) & mask) > ((hole - home) & mask))
      {
         map->buckets[hole] = map->buckets[i];
         hole = i;
      }
      i = (i + 1) & mask;
   }
   map->buckets[hole].hash = 0;
   map->buckets[hole].entry = NULL;
   map->count--;
}

/* Merge the smaller map into the larger one when possible. Keep
 * one empty slot for probe termination even if growth fails. Reverse
 * the overwrite rule on swap to preserve duplicate precedence. */
static void config_file_merge_map(config_file_t *dst, config_file_t *src,
      bool overwrite)
{
   size_t i, cap;
   struct config_index *from = src->entries_map;
   struct config_index *to   = dst->entries_map;
   size_t count = (to ? to->count : 0);
   size_t incoming = (from ? from->count : 0);
   if (!incoming)
      return;
   if (incoming > count && (!to || from->capacity >= to->capacity)
         && count < from->capacity - incoming)
   {
      src->entries_map = to;
      to               = from;
      from             = src->entries_map;
      overwrite        = !overwrite;
      if (!count)
      {
         dst->entries_map = to;
         return;
      }
   }

   for (i = 0, cap = from->capacity; i < cap; i++)
      if (from->buckets[i].hash)
         config_index_put(&to, from->buckets[i].hash, from->buckets[i].entry, overwrite);
   dst->entries_map = to;
}

static void config_file_add_child_list(config_file_t *parent,
      config_file_t *child)
{
   /* No entries borrow from an empty child. Let its teardown release
    * the input and pool without walking or changing the parent. */
   if (!child->entries)
      return;

   /* The child's entries borrow from buffers the child owns; the
    * entries are pilfered below, so the buffers must move with
    * them. */
   if (child->owned_bufs)
   {
      struct config_file_owned_buf *tail = child->owned_bufs;
      while (tail->next)
         tail = tail->next;
      tail->next         = parent->owned_bufs;
      parent->owned_bufs = child->owned_bufs;
      child->owned_bufs  = NULL;
   }
   if (child->entry_pool)
   {
      struct config_file_entry_pool *ptail = child->entry_pool;
      while (ptail->next)
         ptail = ptail->next;
      ptail->next        = parent->entry_pool;
      parent->entry_pool = child->entry_pool;
      child->entry_pool  = NULL;
   }

   if (parent->entries)
   {
      /* Use tracked tail instead of walking the list */
      if (parent->tail)
         parent->tail->next = child->entries;
      else
      {
         struct config_entry_list *head = parent->entries;
         while (head->next)
            head = head->next;
         head->next        = child->entries;
      }
   }
   else
      parent->entries   = child->entries;

   /* Rebase tail.  The child list was appended whole, so its own
    * tracked tail is the new end - walking the merged list to
    * rediscover it re-reads every node that was just spliced. */
   if (child->tail)
      parent->tail = child->tail;
   else if (parent->entries)
   {
      struct config_entry_list *head =
         (struct config_entry_list*)parent->entries;

      while (head->next)
         head = head->next;
      parent->tail = head;
   }
   else
      parent->tail = NULL;

   /* Existing parent keys take priority over included keys. */
   config_file_merge_map(parent, child, false);
   child->entries = NULL;
}

static void config_file_get_realpath(char *s, size_t len,
      char *path, const char *config_path)
{
#if !defined(_WIN32) && !defined(__PSL1GHT__) && !defined(__PS3__)
   if (*path == '~')
   {
      const char *home = getenv("HOME");
      if (home)
      {
         size_t _len = strlcpy(s, home,     len);
         if (_len < len)
            strlcpy(s + _len, path + 1, len - _len);
      }
      else
         strlcpy(s, path + 1, len);
   }
   else
#endif
   {
      if (config_path && *config_path)
         fill_pathname_resolve_relative(s, config_path,
            path, len);
      else
         /* No base path to resolve against: use the include
          * path as-is.  Pre-patch this branch left 's'
          * (a stack buffer in config_file_parse_line)
          * uninitialized, so a '#include' directive inside a
          * config parsed via config_file_new_from_string()
          * with a NULL/empty path handed whatever was on the
          * stack to the loader as a file name.  Copying the
          * path verbatim also makes absolute includes work
          * from pathless configs, which is the only kind
          * that can resolve without a base. */
         strlcpy(s, path, len);
   }
}

static void config_file_add_sub_conf(config_file_t *conf, const char *path,
      size_t len, bool borrow, const char *end)
{
   struct config_include_list *block = conf->includes_tail;
   if (!borrow || !block || block->used == block->cap)
   {
      unsigned cap = 1;
      size_t bytes;
      /* A final directive needs only the header. Otherwise grow
       * borrowed batches gradually, up to 16 paths per block. */
      if (borrow && end && end[1])
      {
         cap = 2;
         if (block && block != conf->includes)
            cap = block->cap < 16 ? block->cap * 2 : 16;
      }
      bytes = sizeof(*block) + (cap - 1) * sizeof(struct config_include_path);
      if (!borrow)
      {
         if (len >= (size_t)-1 - bytes)
            return;
         bytes += len + 1;
      }
      block = (struct config_include_list*)malloc(bytes);
      if (!block && cap > 1)
      {
         cap = 1;
         block = (struct config_include_list*)malloc(sizeof(*block));
      }
      if (!block)
         return;
      block->next = NULL;
      block->used = 1;
      block->cap  = (uint8_t)cap;
      /* A caller buffer or stream window can disappear immediately. */
      if (!borrow)
      {
         memcpy(block + 1, path, len + 1);
         path = (const char*)(block + 1);
      }
      block->path = path;
      block->len  = config_file_cache_len(len);
      if (conf->includes_tail)
         conf->includes_tail->next = block;
      else
         conf->includes = block;
      conf->includes_tail = block;
   }
   else
   {
      struct config_include_path *paths =
            (struct config_include_path*)(block + 1);
      paths[block->used - 1].path = path;
      paths[block->used - 1].len  = len;
      block->used++;
   }
}

const char *config_file_next_reference(const config_file_t *conf,
      const char *previous)
{
   const struct config_reference_paths *refs = conf->references;
   const char *first;
   if (!refs)
      return NULL;
   first = (const char*)(refs + 1);
   if (!previous)
      return first;
   previous += strlen(previous) + 1;
   return previous < first + refs->used ? previous : NULL;
}

static CONFIG_FILE_NOINLINE size_t config_file_add_reference_len(config_file_t *conf,
      const char *path, size_t len, struct config_parse_scratch *scratch)
{
   struct config_reference_paths *refs = conf->references;
   size_t used = refs ? refs->used : 0;
   size_t needed;
   size_t result = len;

   /* Pathless configs keep the spelling from the input. Otherwise
    * reuse the include resolver's buffer, copying only the stored
    * bytes even when the resolver reports a longer source path. */
   if (conf->path)
   {
      if (!scratch->path && !(scratch->path = (char*)malloc(PATH_MAX_LENGTH)))
         return 0;
      result = fill_pathname_abbreviated_or_relative(scratch->path,
            conf->path, path, PATH_MAX_LENGTH);
      path = scratch->path;
      len  = result < PATH_MAX_LENGTH ? result : strlen(path);
   }

   if (len >= (size_t)-1 - sizeof(*refs) - used)
      return 0;
   needed = used + len + 1;
   if (!refs || needed > refs->capacity)
   {
      size_t capacity = needed;
      struct config_reference_paths *grown;
      if (refs && refs->capacity <= ((size_t)-1 - sizeof(*refs)) / 2
            && refs->capacity * 2 > needed)
         capacity = refs->capacity * 2;
      if (!(grown = (struct config_reference_paths*)malloc(sizeof(*refs) + capacity)))
         return 0;
      if (used)
         memcpy(grown + 1, refs + 1, used);
      /* The appended path may itself be borrowed from this config. */
      memcpy((char*)(grown + 1) + used, path, len + 1);
      grown->capacity = capacity;
      free(refs);
      conf->references = refs = grown;
   }
   else
      memcpy((char*)(refs + 1) + used, path, len + 1);
   refs->used = needed;
   return result;
}

size_t config_file_add_reference(config_file_t *conf, const char *path)
{
   struct config_parse_scratch scratch = {0};
   size_t len = config_file_add_reference_len(conf, path,
         conf->path ? 0 : strlen(path), &scratch);
   free(scratch.path);
   return len;
}

static bool config_file_is_directive(const char *line)
{
   /* Callers already checked the leading '#'. */
   if (line[1] == 'i')
      return !strncmp(line + 1, "include ", sizeof("include ") - 1);
   return line[1] == 'r'
         && !strncmp(line + 1, "reference ", sizeof("reference ") - 1);
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static char *config_file_skip_comments(char *line)
{
   /* Skip comment blocks before reserving space for entries.
    * Keep directives in the regular parser and preserve the same
    * in-place line and comment terminators. */
   for (;;)
   {
      char *next = line;
      if (*line == '#')
      {
         if (config_file_is_directive(line))
            break;
         next = strchr(line + 1, '\n');
         *line = '\0';
         if (!next)
            return NULL;
      }
      else if (*line == '\r' && line[1] == '\n')
         next++;
      else if (*line != '\n')
         break;
      *next = '\0';
      line = next + 1;
   }
   return line;
}

/* A heavily annotated prefix can hide a dense run of settings.
 * Establish the real end before inspecting the final quarter: the
 * supplied length may be inaccurate in either direction. */
static size_t config_file_tail_hint(const char *scan,
      size_t average, size_t projected)
{
   size_t remaining = strlen(scan);
   const char *end = scan + remaining;
   const char *quarter = end - remaining / 4;
   const char *first;
   const char *last;
   const char *p;
   size_t i;
   size_t width;
   size_t hint;

   if (remaining < 1024 || memchr(quarter, '#', remaining / 4))
      return projected;

   /* Skip the partial line and require 32 complete settings near
    * the end. A single long literal should not inflate the hint. */
   if (!(first = strchr(quarter, '\n')))
      return projected;
   first++;
   p = first;
   for (i = 0; i < 32; i++)
   {
      const char *next = strchr(p, '\n');
      if (!next || !memchr(p, '=', (size_t)(next - p)))
         return projected;
      p = next + 1;
   }
   width = (size_t)(p - first) / 32;
   if (width < 4 || width >= average)
      return projected;

   /* Use the dense suffix as a lower bound. Adding a separate
    * prefix estimate can push the map into the next size class. */
   last = strrchr(scan, '#');
   if (!last)
      last = scan;
   hint = (size_t)(end - last) / width;
   if (hint > 4096)
      hint = 4096;
   return hint > projected ? hint : projected;
}

/* Length is a hint, never a read bound. Require one sampled line
 * per 16 speculative entries before relying on the byte estimate.
 * Otherwise count lines up to the reservation limit. */
static CONFIG_FILE_NOINLINE size_t config_file_sample_entries(
      const char *buf, size_t len)
{
   const char *scan = buf;
   size_t estimate  = len / 32;
   size_t sample    = estimate > 4096 ? 256 : estimate / 16;
   size_t lines     = 1;
   size_t comments  = 0;
   size_t bytes;

   while (lines <= sample)
   {
      if (!(scan = strchr(scan, '\n')))
         return lines;
      scan++;
      lines++;
      if (*scan == '#' && !config_file_is_directive(scan))
         comments++;
   }

   bytes = (size_t)(scan - buf);
   if (comments * 2 >= sample)
   {
      /* Include surrounding comments in the cost of each setting.
       * The first line survived config_file_skip_comments, so there
       * is always at least one potential entry in the sample. */
      size_t entries = lines - comments;
      size_t average = bytes / entries;
      if (average > 32)
      {
         size_t projected = len / average;
         if (projected < 4096)
         {
            size_t hint = config_file_tail_hint(scan, average, projected);
            return hint > entries ? hint : entries;
         }
      }
   }
   if (estimate <= 4096 && bytes <= sample * 128)
      return estimate;

   while (lines < estimate && lines < 4096
         && (scan = strchr(scan, '\n')) != NULL)
   {
      scan++;
      lines++;
   }
   return lines;
}

/* Initialized configs borrow entry keys and config_hash_span never
 * returns zero. Report only new keys to the callback.
 * A duplicate stays in the list but the first entry wins the lookup. */
static INLINE bool config_file_index_entry(config_file_t *conf,
      struct config_entry_list *entry, uint32_t hash)
{
   return config_index_put(&conf->entries_map, hash, entry, false);
}

/**
 * config_file_parse_buffer:
 *
 * Parse a NUL-terminated buffer of config text into @conf, walking
 * it line by line in place (lines are terminated by overwriting the
 * '\n' - the buffer is consumed).  Shared by the path loader, the
 * from-string constructor and the streaming push parser, so the
 * grammar, include/reference handling and callback behaviour cannot
 * drift between entry points.
 *
 * @len is the buffer length if the caller knows it, 0 otherwise;
 * it is only a sizing hint.
 *
 * Returns 0 on success, -1 on allocation failure (the caller owns
 * the buffer and any cleanup of @conf).
 **/
static int config_file_parse_buffer(config_file_t *conf,
      char *buf, size_t len, config_file_cb_t *cb, unsigned p_opts)
{
   char *line = buf;
   bool may_have_comments;
   size_t hint;
   /* Mark included entries once, even through nested includes. */
   bool readonly = conf->include_depth != 0;
   struct config_parse_scratch scratch = {0};

   if (p_opts & CONFIG_FILE_PARSE_FINAL)
      scratch.window = buf;
   if (line && (*line == '#' || *line == '\n' || *line == '\r'))
      line = config_file_skip_comments(line);
   if (!line || !*line)
      return 0;
   if (line != buf)
   {
      size_t skipped = (size_t)(line - buf);
      len = len > skipped ? len - skipped : 0;
      buf = line;
   }

   hint = len / 32;
   /* From 1 KiB on, sample before reserving both the map and
    * entry block. A single long value can fill the buffer. */
   if (hint >= 32)
      hint = config_file_sample_entries(buf, len);
   if (hint >= 2)
      config_index_reserve(&conf->entries_map, hint);

   /* Small overrides and controller profiles tend to have shorter
    * lines. Round up without increasing the map reservation. */
   if (len && len < 1024)
      hint = (len + 23) / 24;

   /* A writer-generated buffer usually has no comments. Check
    * once before splitting lines so each setting can skip memchr.
    * The length hint is not a bound for caller-owned input. */
   may_have_comments = (p_opts & CONFIG_FILE_PARSE_SHORT)
         || strchr(line, '#') != NULL;
   while (line && *line)
   {
      struct config_entry_list *list = NULL;
      uint32_t hash                  = 0;
      uint8_t base_flags             = CONF_ENTRY_FLG_POOLED;
      char *next;
      char *comment                  = NULL;
      if (may_have_comments)
      {
         /* A comment after a full entry block would otherwise
          * allocate another block just to unwind its first slot. */
         if (*line == '#')
         {
            line = config_file_skip_comments(line);
            if (!line || !*line)
               break;
         }
         next = strchr(line, '\n');
         comment = next ? (char*)memchr(line, '#', (size_t)(next - line))
                        : strchr(line, '#');
      }
      else
         next = strchr(line, '\n');
      if (next)
         *next = '\0';               /* terminate this line in place */

      if (!*line || (*line == '\r' && !line[1]))
         goto next_line;

      /* Entry structs come from the conf's pool: entries are only
       * ever freed en masse (deinitialize) or pilfered wholesale,
       * so one bump allocation replaces the per-line malloc and
       * teardown frees blocks instead of walking a free() per
       * entry.  Pool OOM falls back to plain malloc - the entry is
       * then flagged unpooled and freed individually as before. */
      if (!(list = config_file_entry_pool_alloc(conf,
            hint, len, (size_t)(line - buf))))
      {
         base_flags = 0;
         if (!(list = (struct config_entry_list*)malloc(sizeof(*list))))
         {
            config_parse_scratch_free(&scratch);
            return -1;
         }
      }

      list->readonly  = readonly;
      list->flags     = base_flags;
      list->next      = NULL;

      if (config_file_parse_line(conf, list, line, cb, &hash, p_opts, next,
            comment, &scratch))
      {
         if (conf->entries)
            conf->tail->next = list;
         else
            conf->entries    = list;

         conf->tail = list;

         if (list->key && config_file_index_entry(conf, list, hash)
               && cb && list->value)
            cb->config_file_new_entry_cb(list->key, list->value);
      }
      else
      {
         if (list->flags & CONF_ENTRY_FLG_POOLED)
            config_file_entry_pool_unwind(conf);
         else
            free(list);
      }

next_line:
      if (!next)
         break;
      line = next + 1;
   }

   if (scratch.path || scratch.map)
      config_parse_scratch_free(&scratch);
   return 0;
}

static int config_file_parse_file(config_file_t *conf, char *buf,
      int64_t length, const config_file_io_t *io, config_file_cb_t *cb)
{
   size_t len = length > 0 ? (size_t)length : 0;
   int ret;
   /* If adoption fails, copy the entries and release the input here. */
   if (config_file_adopt_buffer(conf, buf, io))
      return config_file_parse_buffer(conf, buf, len, cb, CONFIG_FILE_PARSE_BORROW);
   ret = config_file_parse_buffer(conf, buf, len, cb, 0);
   io->free_file(buf, io->ud);
   return ret;
}

int config_file_load_file(config_file_t *conf, const char *path,
      config_file_cb_t *cb)
{
   /* The config's own interface wins over the process default, so a
    * caller can serve one config (and its includes) from somewhere
    * else without touching global state other threads share. */
   const config_file_io_t *io;
   int64_t   length    = 0;
   char     *buf       = NULL;
   char     *new_path;
   if (!conf || !conf->entries_map)
      return -1;
   io = conf->io ? conf->io : config_file_io_default;
   /* No io interface registered: the core cannot reach files by
    * itself, so a path load reports file-not-found.  See the
    * registration contract in config_file.h. */
   if (!io)
      return 1;
   if (!(new_path = strdup(path)))
      return 1;
   /* Read the whole file once, then walk it line by line in memory.
    * The previous loop fetched each line with filestream_getline,
    * which reads a byte at a time through the VFS (getc == a 1-byte
    * filestream_read): a config of N bytes cost N virtual read calls
    * plus a malloc per line.  A single slurp turns that into one
    * read and an in-place scan - the same load-then-parse split the
    * from_string path already uses - while every line is handed to
    * the identical config_file_parse_line, so include/reference
    * directives, callbacks, and grammar are byte-for-byte
    * unchanged. */
   if (!(buf = io->read_file(path, &length, io->ud)))
   {
      free(new_path);
      return 1;
   }

   free(conf->path);
   conf->path          = new_path;
   conf->include_depth = 0;

   return config_file_parse_file(conf, buf, length, io, cb);
}

static void config_file_load_include(config_file_t *conf,
      char *path, size_t len, config_file_cb_t *cb,
      struct config_parse_scratch *scratch)
{
   const config_file_io_t *io = conf->io ? conf->io : config_file_io_default;
   config_file_t child;
   struct config_file_entry_pool *shared;
   int ret;
   char *buf;
   int64_t length = 0;
   if (!io)
      return;

   /* Slash-rooted and pathless includes need no resolution.
    * Keep the original truncation and home expansion rules. */
   if (len >= PATH_MAX_LENGTH || *path == '~'
         || (conf->path && *conf->path && *path != '/'))
   {
      if (!scratch->path && !(scratch->path = (char*)malloc(PATH_MAX_LENGTH)))
         return;
      config_file_get_realpath(scratch->path, PATH_MAX_LENGTH, path, conf->path);
      path = scratch->path;
   }
   if (!(buf = io->read_file(path, &length, io->ud)))
      return;
   if (!*buf)
   {
      io->free_file(buf, io->ud);
      return;
   }

   config_file_initialize_with_map(&child, scratch->map);
   scratch->map = NULL;
   if (!child.entries_map)
   {
      io->free_file(buf, io->ud);
      return;
   }
   child.io            = conf->io;
   child.include_depth = conf->include_depth + 1;
   /* The path is borrowed only for this synchronous parse. */
   child.path = path;
   /* Use available parent slots for small includes. Large files
    * benefit from sizing their own first block from the input. */
   shared = conf->entry_pool;
   if (length > 0 && length < 1024 && shared && shared->used < shared->cap)
      child.entry_pool = shared;
   else
      shared = NULL;
   ret = config_file_parse_file(&child, buf, length, io, cb);
   if (shared)
   {
      /* Detach the borrowed chain before either merging or freeing
       * the child. New blocks precede the original head. */
      struct config_file_entry_pool **link = &child.entry_pool;
      while (*link != shared)
         link = &(*link)->next;
      *link = NULL;
   }
   if (!ret)
      config_file_add_child_list(conf, &child);

   /* After a merge the child may hold the old parent map. Both
    * borrow keys, so clearing the hashes suffices. Bound retention
    * and the cost of clearing after a large include. */
   if (!ret && (child.entries_map ? child.entries_map->capacity : 0) <= 64)
   {
      if (child.entries_map)
      {
         memset(child.entries_map->buckets, 0, child.entries_map->capacity * sizeof(*child.entries_map->buckets));
         child.entries_map->count = 0;
      }
      scratch->map = child.entries_map;
      child.entries_map = NULL;
   }
   child.path = NULL;
   config_file_deinitialize(&child);
}

static INLINE char *config_pool_strings(config_file_t *conf, size_t key_len,
      size_t val_len, const char *tail);

static bool config_file_parse_line(config_file_t *conf,
      struct config_entry_list *list, char *line, config_file_cb_t *cb,
      uint32_t *khash, unsigned p_opts, const char *end,
      char *comment, struct config_parse_scratch *scratch)
{
   size_t idx            = 0;
   char *key             = NULL;
   /* Remove any comment text */
   comment = config_file_strip_comment(line, comment);
   /* Check whether entire line is a comment */
   if (comment)
   {
      size_t len;
      if (!strncmp(comment, "include ", sizeof("include ") - 1))
      {
         char *include_line = comment + (sizeof("include ")-1);
         char *value;
         if (conf->include_depth >= MAX_INCLUDE_DEPTH)
            return false;
         value = config_file_extract_value(include_line, &len, NULL);
         if (!len)
            return false;
         /* Only the top-level file writes its directives back. */
         if (!conf->include_depth)
            config_file_add_sub_conf(conf, value, len,
                  (p_opts & CONFIG_FILE_PARSE_BORROW) != 0, end);
         config_file_load_include(conf, value, len, cb, scratch);
      }
      else if (!strncmp(comment, "reference ", sizeof("reference ") - 1))
      {
         char *reference_line = comment + (sizeof("reference ")-1);
         if (!*reference_line)
            return false;
         if (!conf->include_depth)
         {
            char *value = config_file_extract_value(reference_line, &len, NULL);
            config_file_add_reference_len(conf, value, len, scratch);
         }
      }
      else
         return false;
      /* Only directives need an empty entry. Ordinary settings
       * fill both spans and their lengths directly. */
      list->key       = NULL;
      list->value     = NULL;
      list->key_len   = 0;
      list->value_len = 0;
      return true;
   }
   /* Skip to first non-space character */
   while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n')
      line++;
   /* Measure the key span (up to next non-graph char) and hash it
    * with the word-at-a-time internal hash; the classify loop is a
    * compare-only walk with no multiply chain, and the hash then
    * advances four bytes per step over the known span instead of
    * one.  In BORROW mode nothing is copied: the key's terminating
    * NUL is written into the buffer only once the line has proven
    * valid ('=' present, value extracted), overwriting a
    * whitespace/'=' byte the parse has already consumed - so an
    * invalid line bails with the buffer untouched and nothing
    * allocated. */
   {
      const char *key_start = line;
      line = config_file_graph_end(line, end, false);
      idx = (size_t)(line - key_start);
      if (idx == 0)
         return false;
      *khash = config_hash_span(key_start, idx);
      {
         size_t value_len;
         char *value;
         /* Unbound controller inputs use this exact spelling. */
         if (end && end - line >= 8 && !memcmp(line, " = \"nul\"", 8))
         {
            value = line + 4;
            value[3] = '\0';
            value_len = 3;
         }
         else
         {
            /* The writer always separates a key and value with " = ". */
            if (line[0] == ' ' && line[1] == '=' && line[2] == ' ')
               line += 3;
            else
            {
               while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n')
                  line++;
               /* If we don't have an equal sign here,
                * we've got an invalid string. */
               if (*line != '=')
                  return false;
               line++;
            }
            value = config_file_extract_value(line, &value_len, end);
         }
         /* Copy both spans before transient input can be reused. */
         list->value_len = config_file_cache_len(value_len);
         list->key_len   = config_file_cache_len(idx);
         if (p_opts & CONFIG_FILE_PARSE_BORROW)
         {
            ((char*)key_start)[idx] = '\0';
            list->flags |= CONF_ENTRY_FLG_KEY_BORROWED
                  | CONF_ENTRY_FLG_VAL_BORROWED;
            list->key    = (char*)key_start;
            list->value  = value;
            return true;
         }
         key = config_pool_strings(conf, idx, value_len,
               (p_opts & CONFIG_FILE_PARSE_MORE) ? NULL : (end ? end + 1 : ""));
         if (key)
         {
            list->flags |= CONF_ENTRY_FLG_KEY_BORROWED
                  | CONF_ENTRY_FLG_VAL_BORROWED;
            list->value  = key + idx + 1;
         }
         else
         {
            if (!(key = (char*)malloc(idx + 1)))
               return false;
            if (scratch->window && value_len > 1024)
            {
               memcpy(key, key_start, idx);
               key[idx] = '\0';
               list->key = key;
               /* Preserve the key before moving the value to the
                * allocation base. It can then be taken or freed
                * exactly like a separately allocated value. */
               memmove(scratch->window, value, value_len + 1);
               list->value = scratch->window;
               return true;
            }
            if (!(list->value = (char*)malloc(value_len + 1)))
            {
               free(key);
               return false;
            }
         }
         memcpy(key, key_start, idx);
         key[idx] = '\0';
         /* Avoid a second variable-size copy for short settings.
          * Copy a pair if present, then the odd byte. Write the
          * terminator without reloading it from the input. */
         if (value_len <= 3)
         {
            if (value_len >= 2)
               memcpy(list->value, value, 2);
            if (value_len & 1)
               list->value[value_len - 1] = value[value_len - 1];
         }
         else
            memcpy(list->value, value, value_len);
         list->value[value_len] = '\0';
      }
      list->key = key;
   }
   return true;
}

static int config_from_string_internal(
      struct config_file *conf,
      char *from_string,
      const char *path)
{
   if (path && *path)
      conf->path = strdup(path);
   if (!from_string || !*from_string)
      return 0;
   /* Was a second copy of the line loop, differing from the path
    * loader's only in the (always NULL) callback - two places for
    * the grammar to drift apart.  Both now share
    * config_file_parse_buffer. */
   return config_file_parse_buffer(conf, from_string, 0, NULL, 0);
}

bool config_file_deinitialize(config_file_t *conf)
{
   struct config_include_list *inc_tmp = NULL;
   struct config_entry_list *tmp       = NULL;

   if (!conf)
      return false;

   tmp = conf->entries;
   while (tmp)
   {
      struct config_entry_list *hold = NULL;
      if (tmp->key && !(tmp->flags & CONF_ENTRY_FLG_KEY_BORROWED))
         free(tmp->key);
      if (tmp->value && !(tmp->flags & CONF_ENTRY_FLG_VAL_BORROWED))
         free(tmp->value);

      tmp->value = NULL;
      tmp->key   = NULL;

      hold       = tmp;
      tmp        = tmp->next;

      if (hold && !(hold->flags & CONF_ENTRY_FLG_POOLED))
         free(hold);
   }

   inc_tmp = (struct config_include_list*)conf->includes;
   while (inc_tmp)
   {
      struct config_include_list *next = inc_tmp->next;
      free(inc_tmp);
      inc_tmp = next;
   }

   free(conf->references);

   if (conf->path)
      free(conf->path);

   free(conf->entries_map);
   conf->entries_map = NULL;

   /* Borrowed key/value pointers into these buffers were all
    * dropped above, so the backing text and the entry pool can go
    * now. */
   config_file_free_owned(conf);
   config_file_free_pool(conf);

   /* NULL out all pointer fields so that a caller who reuses the
    * struct after deinitialize() -- or who accidentally calls
    * deinitialize() twice -- does not chase dangling pointers.  The
    * free() calls above leave every listed field pointing at freed
    * memory; without these NULLs any subsequent config_* call on
    * this struct is undefined behaviour.  config_file_free() frees
    * the struct itself immediately after this, so for that path the
    * NULLs are redundant but harmless; config_file_deinitialize()
    * is a public API callable on its own. */
   conf->entries       = NULL;
   conf->tail          = NULL;
   conf->includes      = NULL;
   conf->includes_tail = NULL;
   conf->references  = NULL;
   conf->path        = NULL;

   return true;
}

/**
 * config_file_free:
 *
 * Frees config file.
 **/
void config_file_free(config_file_t *conf)
{
   if (config_file_deinitialize(conf))
      free(conf);
}

/**
 * config_file_append_conf:
 *
 * Appends the entries of @new_conf to @conf - the merge half of
 * config_append_file (whose path-loading wrapper lives in
 * config_file_io.c), usable directly when the second config was
 * obtained some other way (parsed from a string, streamed in).
 * The key-value pairs of @new_conf take priority over @conf's.
 * Consumes @new_conf.
 **/
bool config_file_append_conf(config_file_t *conf, config_file_t *new_conf)
{
   if (!new_conf)
      return false;

   if (!new_conf->entries)
   {
      config_file_free(new_conf);
      return true;
   }

   config_file_merge_map(conf, new_conf, true);

   if (new_conf->tail)
   {
      /* The donor list is prepended, so an already-populated
       * destination keeps its own tail.  An empty one has none:
       * leaving tail NULL while entries became non-NULL is the
       * state that made a subsequent config_file_load_file()
       * dereference conf->tail, and a subsequent set splice onto the
       * head and orphan everything behind it. */
      if (!conf->entries)
         conf->tail        = new_conf->tail;
      new_conf->tail->next = conf->entries;
      conf->entries        = new_conf->entries; /* Pilfer. */
      new_conf->entries    = NULL;
      new_conf->tail       = NULL;
   }

   /* Pilfered entries borrow from buffers new_conf owns and live
    * in pool blocks it owns - splice both across before the free
    * below releases them. */
   if (new_conf->owned_bufs)
   {
      struct config_file_owned_buf *tail = new_conf->owned_bufs;
      while (tail->next)
         tail = tail->next;
      tail->next           = conf->owned_bufs;
      conf->owned_bufs     = new_conf->owned_bufs;
      new_conf->owned_bufs = NULL;
   }
   if (new_conf->entry_pool)
   {
      struct config_file_entry_pool *ptail = new_conf->entry_pool;
      while (ptail->next)
         ptail = ptail->next;
      ptail->next          = conf->entry_pool;
      conf->entry_pool     = new_conf->entry_pool;
      new_conf->entry_pool = NULL;
   }

   config_file_free(new_conf);
   return true;
}

/**
 * config_file_new_from_string:
 *
 * Load a config file from a string.
 *
 * NOTE: This will modify @from_string.
 * Pass a copy of source string if original
 * contents must be preserved
 **/
config_file_t *config_file_new_from_string(char *from_string,
      const char *path)
{
   struct config_file *conf      = config_file_new_alloc();
   if (     conf
         && config_from_string_internal(
            conf, from_string, path) != -1)
      return conf;
   if (conf)
      config_file_free(conf);
   return NULL;
}

config_file_t *config_file_new_with_io(const char *path,
      const config_file_io_t *io)
{
   struct config_file *conf;
   if (!io)
      return NULL;
   if (!(conf = config_file_new_alloc()))
      return NULL;
   conf->io = io;
   if (!path || !*path)
      return conf;
   if (config_file_load_file(conf, path, NULL) != 0)
   {
      config_file_free(conf);
      return NULL;
   }
   return conf;
}

static config_file_t *config_new_take_string_internal(
      char *from_string, size_t s_len, const char *path,
      const config_file_io_t *io)
{
   struct config_file *conf = config_file_new_alloc();
   if (!conf)
   {
      free(from_string);
      return NULL;
   }
   conf->io = io;
   if (path && *path)
      conf->path = strdup(path);
   if (from_string && *from_string)
   {
      /* Adopt-and-borrow, exactly like the path loaders.  If the
       * adopt node cannot be allocated, degrade to the copying
       * parse and release the string ourselves - ownership was
       * transferred either way. */
      if (config_file_adopt_buffer(conf, from_string, NULL))
      {
         if (config_file_parse_buffer(conf, from_string, s_len,
               NULL, CONFIG_FILE_PARSE_BORROW) != 0)
         {
            config_file_free(conf);
            return NULL;
         }
      }
      else
      {
         int ret = config_file_parse_buffer(conf, from_string, s_len,
               NULL, 0);
         free(from_string);
         if (ret != 0)
         {
            config_file_free(conf);
            return NULL;
         }
      }
   }
   else
      free(from_string);
   return conf;
}

config_file_t *config_file_new_take_string_with_io(char *from_string,
      size_t s_len, const char *path, const config_file_io_t *io)
{
   config_file_t *conf = config_new_take_string_internal(from_string,
         s_len, path, io);
   return conf;
}

config_file_t *config_file_new_take_string(char *from_string,
      size_t s_len, const char *path)
{
   return config_new_take_string_internal(from_string, s_len, path,
         NULL);
}

/* Streaming (push) parser - see the contract in config_file.h.
 *
 * Copy through the last newline of each slice, parse, then reuse
 * the window for the remaining bytes. Only an incomplete line must
 * survive across pushes. Parsing goes through
 * config_file_parse_buffer, the identical line loop behind every
 * other entry point, so streamed output cannot drift from slurped
 * output. */
struct config_file_stream
{
   config_file_t *conf;
   char *win;        /* accumulation window (unparsed tail + incoming) */
   size_t cap;       /* window allocation                              */
   size_t len;       /* unparsed bytes held at win[0..len)             */
   bool oom;
   bool trimmed;     /* used the one-time window growth adjustment    */
   bool ended;       /* an embedded NUL ended the stream (see push)    */
};

config_file_stream_t *config_file_stream_new(const char *path)
{
   config_file_stream_t *st = (config_file_stream_t*)
         malloc(sizeof(*st));
   if (!st)
      return NULL;
   st->win      = NULL;
   st->cap      = 0;
   st->len      = 0;
   st->oom      = false;
   st->ended    = false;
   st->trimmed  = false;
   if (!(st->conf = config_file_new_alloc()))
   {
      free(st);
      return NULL;
   }
   if (path && *path)
   {
      if (!(st->conf->path = strdup(path)))
      {
         config_file_free(st->conf);
         free(st);
         return NULL;
      }
   }
   return st;
}

static bool config_file_stream_copy(config_file_stream_t *stream,
      const char *data, size_t len, bool complete)
{
   size_t need;
   /* Grow the window to hold tail + packet + NUL. The total is checked
    * before the capacity comparison: a sum that wrapped would compare
    * small, pass, and leave the memcpy below writing len bytes into a
    * window sized for the wrapped value. */
   if (len > ((size_t)-1) - stream->len - 1)
   {
      stream->oom = true;
      return false;
   }
   need = stream->len + len + 1;
   if (need > stream->cap)
   {
      size_t new_cap = stream->cap ? stream->cap : 512;
      char *new_win;
      /* Keep a little headroom for the key, newline and NUL at
       * each power of two. A 64 KiB value should not need a
       * 128 KiB window just for its delimiters. */
      if (need <= 1024)
         new_cap = need <= 512 ? 512 : 1024;
      else if (need <= 2048)
         new_cap = 2048;
      else if (need <= 4096 + 128)
         new_cap = 4096 + 128;
      else
      {
         /* Avoid doubling just to finish one long line. If later
          * lines outgrow it, resume geometric growth. */
         size_t payload = new_cap - 128;
         new_cap = need;
         if (complete && !stream->trimmed)
            stream->trimmed = true;
         else if (payload <= ((size_t)-1 - 128) / 2 && payload * 2 > need)
            new_cap = payload * 2;
         if (new_cap <= (size_t)-1 - 128)
            new_cap += 128;
      }
      /* A complete initial batch is a useful estimate for later
       * packets. Keep headroom for a partial line across pushes,
       * then resume normal growth if a larger packet arrives. */
      if (!stream->cap && complete && need > 1024
            && need <= 4096 && new_cap - need > 128)
         new_cap = need + 128;
      if (!(new_win = (char*)realloc(stream->win, new_cap)))
      {
         stream->oom = true;
         return false;
      }
      stream->win = new_win;
      stream->cap = new_cap;
   }

   memcpy(stream->win + stream->len, data, len);
   stream->len += len;
   stream->win[stream->len] = '\0';
   return true;
}

static void config_file_reserve_suffix(config_file_t *conf,
      const char *tail, size_t left, size_t count, bool whole_packet);

#define CONFIG_FILE_FIRST_STRING_BLOCK 512
static CONFIG_FILE_NOINLINE char *config_stream_copy_batch(
      config_file_t *conf, const char *src, size_t len);

bool config_file_stream_push(config_file_stream_t *stream,
      const void *data, size_t len)
{
   const char *src = (const char*)data;

   if (!stream || stream->oom)
      return false;
   if (!data || !len || stream->ended)
      return true;

   /* An embedded NUL ends the stream, to keep streamed output
    * structurally identical to handing the same bytes to
    * config_file_new_from_string: the slurp path's line walk
    * cannot see past a NUL (strchr stops there), so it parses the
    * NUL-truncated line as its final line and drops everything
    * after.  Without this clamp the stream would drop only to the
    * end of the current window and then keep parsing later
    * packets - a structural divergence on non-text input, found by
    * inspection and pinned by the differential fuzzer.  Bytes
    * before the NUL still parse; later pushes are accepted and
    * discarded. */
   {
      const char *nulp = (const char*)memchr(data, '\0', len);
      if (nulp)
      {
         len           = (size_t)(nulp - (const char*)data);
         stream->ended = true;
         if (!len)
            return true;
      }
   }

   if (len < CONFIG_FILE_FIRST_STRING_BLOCK / 2 && !stream->win
         && src[len - 1] == '\n')
   {
      char *batch = config_stream_copy_batch(stream->conf, src, len);
      if (batch)
      {
         if (batch == config_file_empty_value)
            return true;
         if (config_file_parse_buffer(stream->conf, batch, 0, NULL,
                  CONFIG_FILE_PARSE_MORE) != 0)
            stream->oom = true;
         return !stream->oom;
      }
   }

   while (len)
   {
      size_t slice = len > 4096 ? 4096 : len;
      size_t cut   = slice;
      /* The retained prefix contains no newline. Finish lines over
       * 1 KiB separately to avoid growing the window for a long
       * prefix plus a full slice. Keep batching shorter lines. */
      const char *end = slice >= 256
            ? (const char*)memchr(src, '\n', len) : NULL;
      if (slice >= 256 && !end)
         return config_file_stream_copy(stream, src, len, false);
      if (end && (stream->len >= 1024
               || (size_t)(end - src) >= 1024 - stream->len))
         slice = cut = (size_t)(end - src) + 1;
      else
      {
         /* Skip long suffixes a block at a time before locating
          * the last newline within the remaining bytes. */
         while (cut >= 128 && !memchr(src + cut - 128, '\n', 128))
            cut -= 128;
         while (cut && src[cut - 1] != '\n')
            cut--;
      }
      if (cut)
      {
         if (!config_file_stream_copy(stream, src, cut, true))
            return false;
         if (stream->len >= 1024 && stream->len <= 4096
               && *stream->win != '#')
         {
            config_file_t *conf = stream->conf;
            if (!conf->entries || (conf->entries_map ? conf->entries_map->capacity : 0) <= 128)
               config_file_reserve_suffix(conf, stream->win, stream->len,
                     0, cut == len);
         }
         if (config_file_parse_buffer(stream->conf, stream->win,
               0, NULL, CONFIG_FILE_PARSE_MORE
               | (cut < 128 ? CONFIG_FILE_PARSE_SHORT : 0)) != 0)
         {
            stream->oom = true;
            return false;
         }
         stream->len = 0;
         /* Within this packet, leave the partial line in place
          * for the next slice instead of copying it separately. */
         if (slice < len)
            slice = cut;
      }
      if (slice > cut && !config_file_stream_copy(stream,
            src + cut, slice - cut, false))
         return false;
      src += slice;
      len -= slice;
   }
   return true;
}

config_file_t *config_file_stream_finish(config_file_stream_t *stream)
{
   config_file_t *conf;

   if (!stream)
      return NULL;

   conf = stream->conf;

   /* Parse the final, newline-less tail as its last line */
   if (!stream->oom && stream->len)
   {
      if (config_file_parse_buffer(conf, stream->win, 0, NULL,
               CONFIG_FILE_PARSE_FINAL) != 0)
         stream->oom = true;
      else if (conf->tail && conf->tail->value == stream->win)
      {
         struct config_entry_list *entry = conf->tail;
         size_t n = entry->value_len;
         /* The last entry now owns the window. Trim excess space
          * left by earlier lines if possible. An uncached length
          * here is at least 65536, so a scan may be unnecessary. */
         if (!n && stream->cap > 65536 + 256)
            n = strlen(stream->win);
         if (n && stream->cap - n > 256)
         {
            char *value = (char*)realloc(stream->win, n + 1);
            if (value)
               entry->value = value;
         }
         stream->win = NULL;
      }
   }

   if (stream->oom)
   {
      config_file_free(conf);
      conf = NULL;
   }

   free(stream->win);
   free(stream);
   return conf;
}

void config_file_stream_free(config_file_stream_t *stream)
{
   if (!stream)
      return;
   if (stream->conf)
      config_file_free(stream->conf);
   free(stream->win);
   free(stream);
}

static void config_file_initialize_with_map(config_file_t *conf,
      struct config_index *map)
{
   conf->path                     = NULL;
   conf->owned_bufs               = NULL;
   conf->io                       = NULL;
   conf->entry_pool               = NULL;
   conf->entries_map              = map;
   conf->entries                  = NULL;
   conf->tail                     = NULL;
   conf->references               = NULL;
   conf->includes                 = NULL;
   conf->includes_tail            = NULL;
   conf->include_depth            = 0;
   conf->flags                    = 0;

   if (map)
      return;

   /* Every key handed to the map is the 'key' field of a
    * struct config_entry_list that the config file itself owns and
    * that always outlives the map (config_file_deinitialize tears
    * the entry list down after the map, config_unset removes the
    * map slot before freeing the key, and both config_file_add_
    * child_list and config_append_file pilfer the donor's entries
    * before freeing the donor). Storing a second private copy of
    * every key therefore buys nothing but an allocation per entry
    * on load and a free() per entry on teardown. */
   config_index_reserve(&conf->entries_map, 1);
}

void config_file_initialize(struct config_file *conf)
{
   if (conf)
      config_file_initialize_with_map(conf, NULL);
}

config_file_t *config_file_new_alloc(void)
{
   struct config_file *conf = (struct config_file*)malloc(sizeof(*conf));
   if (!conf)
      return NULL;
   config_file_initialize(conf);
   if (!conf->entries_map)
   {
      free(conf);
      return NULL;
   }
   return conf;
}

void config_file_reserve(config_file_t *conf, size_t entries)
{
   /* Leave room for power-of-two rounding and the map's load factor. */
   if (conf && conf->entries_map && entries <= (size_t)-1 / 8 / sizeof(void*))
      config_index_reserve(&conf->entries_map, entries);
}

/* A lookup needs no spare insertion slot. In particular, crossing the
 * load threshold on the last insert must not grow the map on a read. */
static INLINE struct config_entry_list *config_find_entry(
      const config_file_t *conf, const char *key, uint32_t hash, uint32_t *slot)
{
   struct config_index *map = conf->entries_map;
   size_t i;
   if (!map)
      return NULL;
   i = config_index_slot(map, hash, key);
   if (slot)
      *slot = (uint32_t)i;
   return map->buckets[i].entry;
}

struct config_entry_list *config_get_entry_len(
      const config_file_t *conf, const char *key, size_t key_len)
{
   if (!conf->entries_map || !conf->entries_map->count)
      return NULL;
   return config_find_entry(conf, key, config_hash_span(key, key_len), NULL);
}

CONFIG_FILE_NOINLINE struct config_entry_list *config_get_entry(
      const config_file_t *conf, const char *key)
{
   if (!conf->entries_map || !conf->entries_map->count)
      return NULL;
   return config_find_entry(conf, key, config_hash_span(key, strlen(key)), NULL);
}

/**
 * config_get_double:
 *
 * Extracts a double from config file.
 *
 * @return true if found, otherwise false.
 **/
bool config_get_double(config_file_t *conf, const char *key, double *in)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);

   if (!entry || !entry->value)
      return false;

   *in = rstrtod(entry->value, NULL);
   return true;
}

/**
 * config_get_float:
 *
 * Extracts a float from config file.
 *
 * @return true if found, otherwise false.
 **/
bool config_get_float(config_file_t *conf, const char *key, float *in)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);

   if (!entry || !entry->value)
      return false;

   *in = rstrtof(entry->value, NULL);
   return true;
}

/* Callers limit the input to eight hex digits. ULONG_MAX asks
 * for library conversion, including an exact match on 32-bit hosts. */
static CONFIG_FILE_NOINLINE unsigned long config_hex_digits(
      const char *s, size_t len)
{
   unsigned long val = 0;
   if (!len)
      return ULONG_MAX;
   do
   {
      unsigned c = (unsigned char)*s++;
      unsigned digit = c - '0';
      if (digit > 9)
      {
         digit = c - 'a';
         if (digit > 5)
            digit = c - 'A';
         if (digit > 5)
            return ULONG_MAX;
         digit += 10;
      }
      val = val * 16 + digit;
   } while (--len);
   return *s ? ULONG_MAX : val;
}

/* The nine-character limit leaves at most seven hex digits or
 * eight octal digits after the prefix. Both fit in signed long. */
static long config_prefixed_integer(const char *s, size_t len)
{
   long val = 0;
   if (*s == 'x' || *s == 'X')
   {
      unsigned long digits = config_hex_digits(s + 1, len - 1);
      return digits == ULONG_MAX ? LONG_MAX : (long)digits;
   }
   do
   {
      unsigned digit = (unsigned char)*s++ - '0';
      if (digit > 7)
         return LONG_MAX;
      val = val * 8 + digit;
   } while (--len);
   return *s ? LONG_MAX : val;
}

/* The caller handles single digits and passes two to nine bytes.
 * Nine decimal digits fit in long. LONG_MAX requests the library
 * conversion for signed prefixes, whitespace or a leading plus. For negative
 * decimals the unsigned getters convert to the library result width
 * before checking the destination range, just as strtoul does. */
static CONFIG_FILE_NOINLINE long config_parse_integer(
      const char *s, size_t len)
{
   bool negative = *s == '-';
   long val = 0;
   if (*s == '0')
      return config_prefixed_integer(s + 1, len - 1);
   if (negative)
   {
      s++;
      len--;
      if (len > 1 && *s == '0')
         return LONG_MAX;
   }
   do
   {
      unsigned digit = (unsigned char)*s++ - '0';
      if (digit > 9)
         return LONG_MAX;
      val = val * 10 + digit;
   } while (--len);
   if (*s)
      return LONG_MAX;
   return negative ? -val : val;
}

static INLINE long config_small_integer(const struct config_entry_list *entry)
{
   size_t len = entry->value_len;
   const char *s = entry->value;
   if (!len || len > 9)
      return LONG_MAX;
   if (len == 1)
   {
      unsigned digit = (unsigned char)*s - '0';
      if (digit <= 9 && !s[1])
         return digit;
      return LONG_MAX;
   }
   return config_parse_integer(s, len);
}

bool config_get_int(config_file_t *conf, const char *key, int *in)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);

   if (entry && entry->value)
   {
      long val;
      errno = 0;
      val = config_small_integer(entry);
      if (val == LONG_MAX)
      {
         char *end = NULL;
         val = strtol(entry->value, &end, 0);

         if (errno != 0 || end == entry->value || *end != '\0')
            return false;
      }

      if (val < INT_MIN || val > INT_MAX)
         return false;

      *in = (int)val;
      return true;
   }

   return false;
}

static INLINE bool config_get_ulong(config_file_t *conf, const char *key,
      unsigned long *out)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);
   long parsed;
   if (!entry || !entry->value)
      return false;
   errno = 0;
   parsed = config_small_integer(entry);
   if (parsed != LONG_MAX)
      *out = (unsigned long)parsed;
   else
   {
      char *end = NULL;
      unsigned long val = strtoul(entry->value, &end, 0);
      if (errno != 0 || end == entry->value || *end != '\0')
         return false;
      *out = val;
   }
   return true;
}

bool config_get_size_t(config_file_t *conf, const char *key, size_t *in)
{
   unsigned long val;
   if (!config_get_ulong(conf, key, &val))
      return false;
#if (SIZE_MAX < ULONG_MAX)
   if (val > SIZE_MAX)
      return false;
#endif
   *in = (size_t)val;
   return true;
}

#if defined(__STDC_VERSION__) && __STDC_VERSION__>=199901L
bool config_get_uint64(config_file_t *conf, const char *key, uint64_t *in)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);

   if (entry && entry->value)
   {
      uint64_t val;
      long parsed;
      errno = 0;
      parsed = config_small_integer(entry);
      if (parsed != LONG_MAX)
         val = (uint64_t)parsed;
      else
      {
         char *end = NULL;
         val = (uint64_t)strtoull(entry->value, &end, 0);

         if (errno != 0 || end == entry->value || *end != '\0')
            return false;
      }

      *in = val;
      return true;
   }
   return false;
}
#endif

bool config_get_uint(config_file_t *conf, const char *key, unsigned *in)
{
   unsigned long val;
   if (!config_get_ulong(conf, key, &val) || val > UINT_MAX)
      return false;
   *in = (unsigned)val;
   return true;
}

bool config_get_hex(config_file_t *conf, const char *key, unsigned *in)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);

   if (entry && entry->value)
   {
      const char *s = entry->value;
      size_t len = entry->value_len;
      unsigned long val;
      errno = 0;
      if (len >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
      {
         s += 2;
         len -= 2;
      }
      val = len <= 8 && *s != '-' && *s != '+'
            ? config_hex_digits(s, len) : ULONG_MAX;
      if (val == ULONG_MAX)
      {
         char *end = NULL;
         val = strtoul(entry->value, &end, 16);
         if (errno != 0 || end == entry->value || *end != '\0')
            return false;
      }

      if (val > UINT_MAX)
         return false;

      *in = (unsigned)val;
      return true;
   }

   return false;
}

/**
 * config_get_char:
 *
 * Extracts a single char from config file.
 * If value consists of several chars, this is an error.
 *
 * @return true if found, otherwise false.
 **/
bool config_get_char(config_file_t *conf, const char *key, char *in)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);

   if (entry && entry->value)
   {
      if (entry->value[0] && entry->value[1])
         return false;

      *in = *entry->value;
      return true;
   }

   return false;
}

static CONFIG_FILE_NOINLINE char *config_dup_value(
      const struct config_entry_list *entry)
{
   size_t len = entry->value_len ? entry->value_len : strlen(entry->value);
   char *value = (char*)malloc(len + 1);
   if (value)
      memcpy(value, entry->value, len + 1);
   return value;
}

char *config_take_string_cached(config_file_t *conf, const char *key,
      uint16_t *cached_len)
{
   char *value                     = NULL;
   struct config_entry_list *entry = config_get_entry(conf, key);

   if (cached_len)
      *cached_len = 0;
   if (!entry || !entry->value || !*entry->value)
      return NULL;

   if (entry->flags & CONF_ENTRY_FLG_VAL_BORROWED)
   {
      /* The string lives in the conf's adopted buffer: hand the
       * caller a copy it can own. */
      if (!(value = config_dup_value(entry)))
         return NULL;
   }
   else
      value = entry->value;

   if (cached_len)
      *cached_len = entry->value_len;
   entry->value     = NULL;
   entry->value_len = 0;
   entry->flags    &= (uint8_t)~(CONF_ENTRY_FLG_VAL_BORROWED
                            | CONF_ENTRY_SPARE_MASK);
   return value;
}

char *config_take_string(config_file_t *conf, const char *key)
{
   return config_take_string_cached(conf, key, NULL);
}

/* On success the caller owns *str. Leave it untouched on failure. */
bool config_get_string(config_file_t *conf, const char *key, char **str)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);
   char *dup;

   if (!entry || !entry->value)
      return false;

   if (!(dup = config_dup_value(entry)))
      return false;

   *str = dup;
   return true;
}

/**
  * config_get_config_path:
  *
  * Extracts a string to a preallocated buffer.
  * Avoid memory allocation.
  **/
size_t config_get_config_path(config_file_t *conf, char *s, size_t len)
{
   /* Pathless configs are a supported shape - every
    * config_file_new_from_string() caller produces one - and
    * conf->path is NULL for them, which strlcpy() is not required
    * to survive. */
   if (conf && conf->path)
      return strlcpy(s, conf->path, len);
   if (len)
      *s = '\0';
   return 0;
}

CONFIG_FILE_NOINLINE bool config_get_array(config_file_t *conf, const char *key,
      char *s, size_t len)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);
   if (!entry || !entry->value || !len)
      return false;
#ifdef LIBRETRO_STRL_CHECK_OVERLAP
   /* Keep the overlap diagnostic in the checked copy routine. */
   return strlcpy(s, entry->value, len) < len;
#else
   /* Zero also represents unknown lengths, including values too
    * long for the cache. An empty string needs no scan. */
   if (!entry->value_len && *entry->value)
      return strlcpy(s, entry->value, len) < len;
   if (entry->value_len < len)
   {
      memcpy(s, entry->value, (size_t)entry->value_len + 1);
      return true;
   }
   memcpy(s, entry->value, len - 1);
   s[len - 1] = '\0';
   return false;
#endif
}

bool config_get_path(config_file_t *conf, const char *key,
      char *s, size_t len)
{
#if defined(RARCH_CONSOLE) || !defined(RARCH_INTERNAL)
   return config_get_array(conf, key, s, len);
#else
   const struct config_entry_list *entry = config_get_entry(conf, key);
   if (entry && entry->value)
   {
      fill_pathname_expand_special(s, entry->value, len);
      return true;
   }
   return false;
#endif
}

/**
 * config_get_bool:
 *
 * Extracts a boolean from config.
 * Valid boolean true are "true" and "1". Valid false are "false" and "0".
 * Other values will be treated as an error.
 *
 * @return true if preconditions are true, otherwise false.
 **/
bool config_get_bool(config_file_t *conf, const char *key, bool *in)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);
   if (!entry || !entry->value)
      return false;
   if      (
         entry->value[0] == '1'
      && entry->value[1] == '\0'
         )
      *in = true;
   else if (
         entry->value[0] == 't'
      && entry->value[1] == 'r'
      && entry->value[2] == 'u'
      && entry->value[3] == 'e'
      && entry->value[4] == '\0'
         )
      *in = true;
   else if (
         entry->value[0] == '0'
      && entry->value[1] == '\0'
         )
      *in = false;
   else if (
         entry->value[0] == 'f'
      && entry->value[1] == 'a'
      && entry->value[2] == 'l'
      && entry->value[3] == 's'
      && entry->value[4] == 'e'
      && entry->value[5] == '\0'
         )
      *in = false;
   else
      return false;
   return true;
}

/* The first member links these blocks into the same ownership chain as
 * parsed buffers, including when a config is appended to another one.
 * Start small for sparse overrides. Large strings and allocation failures
 * take the ordinary per-string path. */
struct config_string_block
{
   struct config_file_owned_buf owner;
   size_t remaining;
};

/* A known suffix length lets copied input skip intermediate map
 * sizes. Sample away from the prefix so a long value or repeated
 * overrides after ordinary settings need not inflate the map. */
static size_t config_file_suffix_entries(const char *tail, size_t left)
{
   const char *first = strchr(tail + left / 2, '\n');
   const char *p;
   size_t key_len;
   size_t i;
   size_t width;
   if (!first)
      return 0;
   first++;
   key_len = strcspn(first, " =\t\r\n");
   if (!key_len || key_len > 128)
      return 0;
   p = first;
   for (i = 0; i < 8; i++)
   {
      const char *next = strchr(p, '\n');
      if (!next || *p == '#' || !memchr(p, '=', (size_t)(next - p)))
         return 0;
      if (i && !strncmp(first, p, key_len + 1))
         return 0;
      p = next + 1;
   }
   /* Allow for wider lines outside the sample. */
   width = (size_t)(p - first) / 8;
   if (width < 32)
      width = 32;
   return left / (width + width / 4);
}

static char *config_string_block_alloc(config_file_t *conf,
      size_t cap, size_t need)
{
   struct config_string_block *block = (struct config_string_block*)
         malloc(sizeof(*block) + cap);
   if (!block)
      return NULL;
   block->owner.next = conf->owned_bufs;
   block->owner.data = NULL;
   block->owner.io   = NULL;
   block->remaining  = cap - need;
   conf->owned_bufs  = &block->owner;
   return (char*)(block + 1) + block->remaining;
}

/* Copy complete lines into the low end of the string block.
 * Strings grow down from the high end. Each setting replaces at
 * least an equals sign and newline with two terminators, so len
 * bytes suffice for all strings. Keep the two regions disjoint,
 * including the extra NUL on the input. */
static CONFIG_FILE_NOINLINE char *config_stream_copy_batch(
      config_file_t *conf, const char *src, size_t len)
{
   struct config_file_owned_buf *head = conf->owned_bufs;
   char *batch;
   /* NULL requests the window path. An empty result skips a packet
    * with no settings or directives. The caller guarantees a final
    * newline, which also stops either directive prefix comparison. */
   if (*src == '#')
      return config_file_is_directive(src) || memchr(src, '\n', len - 1)
            ? NULL : config_file_empty_value;
   if (!head)
   {
      char *end;
      /* Check for a setting only before allocating the first block.
       * Later packets can reuse space even for ignored lines. */
      if (!memchr(src, '=', len))
         return memchr(src, '#', len) ? NULL : config_file_empty_value;
      end = config_string_block_alloc(conf, CONFIG_FILE_FIRST_STRING_BLOCK, 0);
      if (!end)
         return NULL;
      batch = end - CONFIG_FILE_FIRST_STRING_BLOCK;
   }
   else
   {
      struct config_string_block *block = (struct config_string_block*)head;
      if (!head->data && block->remaining > 2 * len)
         batch = (char*)(block + 1);
      else
      {
         /* We excluded a leading '#'. With no interior
          * newline the parser can allocate at most one entry and
          * cannot recurse into an include. Leave that slot free
          * and fit the line plus its NUL in the unused slots. */
         struct config_file_entry_pool *pool;
         if (memchr(src, '\n', len - 1))
            return NULL;
         pool = conf->entry_pool;
         if (!pool || pool->cap - pool->used <= 1 + len / sizeof(pool->slab[0]))
            return NULL;
         batch = (char*)&pool->slab[pool->used + 1];
      }
   }
   memcpy(batch, src, len);
   batch[len] = '\0';
   return batch;
}

static void config_file_reserve_suffix(config_file_t *conf,
      const char *tail, size_t left, size_t count, bool whole_packet)
{
   size_t reserve;
   /* Stream windows pass zero. The copied-input caller supplies
    * the number of keys already indexed before this suffix. */
   if (!count && conf->entries)
   {
      /* A later stream batch can move one resize ahead of entry
       * allocation. A matching hash suppresses only this hint. */
      size_t used = (conf->entries_map ? conf->entries_map->count : 0);
      size_t limit = (conf->entries_map ? conf->entries_map->capacity : 0) / 2;
      size_t n;
      if (used < limit / 2 || used >= limit)
         return;
      n = strcspn(tail, " =\t\r\n");
      if (!n || n > 128
            || conf->entries_map->buckets[config_index_slot(conf->entries_map,
                  config_hash_span(tail, n), NULL)].hash
            || config_file_suffix_entries(tail, left) <= limit - used)
         return;
      reserve = limit + 1;
      whole_packet = false;
   }
   else
   {
      size_t hint = config_file_suffix_entries(tail, left);
      /* Leave room for the prefix below the 4096-key boundary. */
      if (hint > 3072)
         hint = 3072;
      if (hint <= count || hint <= 8)
         return;
      reserve = count + hint;
   }
   config_index_reserve(&conf->entries_map, reserve);
   /* A complete stream packet trades at least an equals sign
    * and a newline per setting for two terminators. Skip partial
    * packets and comments, which give a poor size estimate.
    * On failure the parser still allocates blocks on demand. */
   if (whole_packet && !conf->owned_bufs && !memchr(tail, '#', left))
      config_string_block_alloc(conf, left, 0);
}

static INLINE size_t config_string_capacity(
      config_file_t *conf, size_t need, const char *tail,
      size_t cap)
{
   struct config_file_owned_buf *head = conf->owned_bufs;
   /* Setters and incomplete stream packets have no known tail. */
   if (tail)
   {
      if (!*tail)
         return need;
      /* Limit suffix scans to the first two blocks. Each remaining
       * pair replaces '=' and a newline with two terminators. Allow
       * one extra byte for a missing final newline. */
      if (cap > 512 && (!head || !head->next))
      {
         size_t left = strlen(tail);
         size_t count = (conf->entries_map ? conf->entries_map->count : 0);
         /* Only speculate after seeing enough distinct keys. */
         if (count >= 16 && left >= 1024)
            config_file_reserve_suffix(conf, tail, left, count, false);
         if (left < cap - need)
            return need + left + 1;
      }
   }
   if (need > 512)
   {
      /* Allow up to 128 extra bytes to fit another pair. */
      size_t packed = ((4096 + 128) / need) * need;
      if (packed > cap)
         return packed;
   }
   return cap;
}

/* Keep allocation and sizing off the per-setting path. */
static CONFIG_FILE_NOINLINE char *config_string_block_new(
      config_file_t *conf, size_t need, const char *tail,
      struct config_string_block *block)
{
   size_t cap = block || need > 512 ? 4096 : CONFIG_FILE_FIRST_STRING_BLOCK;
   if (tail || need > 512)
      cap = config_string_capacity(conf, need, tail, cap);
   return config_string_block_alloc(conf, cap, need);
}

static INLINE char *config_pool_strings(config_file_t *conf, size_t key_len,
      size_t val_len, const char *tail)
{
   struct config_file_owned_buf *head = conf->owned_bufs;
   struct config_string_block *block = head && !head->data
         ? (struct config_string_block*)head : NULL;
   size_t need;
   if (key_len > 1024 || val_len > 1024)
      return NULL;
   need = key_len + val_len + 2;
   if (!block || block->remaining < need)
      return config_string_block_new(conf, need, tail, block);
   block->remaining -= need;
   return (char*)(block + 1) + block->remaining;
}

static void config_set_string_len(config_file_t *conf, const char *key,
      const char *val, size_t val_len)
{
   size_t key_len;
   uint32_t hash;
   struct config_entry_list *entry = NULL;
   if (!conf || !key || !val)
      return;
   /* conf->tail is authoritative, so an insert appends onto it
    * whichever path got here - the lookup below decides only whether
    * this is an insert at all.  It used to also have to find the end
    * of the list, walking every entry on each miss, which is what
    * made CONF_FILE_FLG_GUARANTEED_NO_DUPLICATES worth setting:
    * 203701 fresh inserts took 126s through the walk against 0.17s
    * past it.  That difference is gone, and with it the only reason
    * to skip the lookup. */
   key_len = strlen(key);
   hash    = config_hash_span(key, key_len);
   if (!(conf->flags & CONF_FILE_FLG_GUARANTEED_NO_DUPLICATES))
   {
      if ((entry = config_find_entry(conf, key, hash, NULL)))
      {
         char *owned;
         /* Unchanged value: still the common case when a whole
          * settings block is written back, and it must stay
          * allocation-free. Boolean toggles and single-digit
          * changes can skip strcmp on the first byte. */
         if (entry->value && *entry->value == *val
               && !strcmp(entry->value, val))
            return;
         if (!val_len)
            val_len = strlen(val);
         owned = (entry->flags & CONF_ENTRY_FLG_VAL_BORROWED)
               ? NULL : entry->value;
         /* Two zero lengths can mean an uncached long value and
          * an empty replacement. Release that buffer as usual. */
         if (owned && val_len && val_len == entry->value_len)
            memmove(owned, val, val_len);
         else if (owned && entry->value_len <= 64
               && val_len != entry->value_len
               && val_len <= (size_t)entry->value_len
                  + (entry->flags >> CONF_ENTRY_SPARE_SHIFT))
         {
            /* Remember up to 31 spare bytes for subsequent growth.
             * Keep releasing large buffers on shrink. */
            unsigned spare = entry->value_len
                  + (entry->flags >> CONF_ENTRY_SPARE_SHIFT) - (unsigned)val_len;
            if (spare > 31)
               spare = 31;
            memmove(owned, val, val_len + 1);
            entry->value_len = (uint16_t)val_len;
            entry->flags = (uint8_t)((entry->flags & ~CONF_ENTRY_SPARE_MASK)
                  | (spare << CONF_ENTRY_SPARE_SHIFT));
         }
         else
         {
            /* Copy before freeing so an allocation failure leaves the
             * entry intact and val can point inside the old string. */
            char *new_val = (char*)malloc(val_len + 1);
            if (!new_val)
               return;
            memcpy(new_val, val, val_len + 1);
            free(owned);
            entry->flags    &= (uint8_t)~(CONF_ENTRY_FLG_VAL_BORROWED
                                        | CONF_ENTRY_SPARE_MASK);
            entry->value     = new_val;
            entry->value_len = config_file_cache_len(val_len);
         }
         entry->readonly  = false;
         conf->flags     |= CONF_FILE_FLG_MODIFIED;
         return;
      }
   }
   if (!val_len)
      val_len = strlen(val);
   if (!(entry = config_file_entry_pool_alloc(conf, 0, 0, 0)))
      return;
   entry->readonly  = false;
   entry->flags     = CONF_ENTRY_FLG_POOLED;
   entry->next      = NULL;
   entry->key       = (conf->flags & CONF_FILE_FLG_POOL_STRINGS)
         ? config_pool_strings(conf, key_len, val_len, NULL) : NULL;
   if (entry->key)
   {
      entry->value = entry->key + key_len + 1;
      entry->flags |= CONF_ENTRY_FLG_KEY_BORROWED | CONF_ENTRY_FLG_VAL_BORROWED;
   }
   else
   {
      entry->key   = (char*)malloc(key_len + 1);
      entry->value = (char*)malloc(val_len + 1);
      if (!entry->key || !entry->value)
      {
         free(entry->key);
         free(entry->value);
         config_file_entry_pool_unwind(conf);
         return;
      }
   }
   memcpy(entry->key,   key, key_len + 1);
   memcpy(entry->value, val, val_len + 1);
   entry->key_len   = config_file_cache_len(key_len);
   entry->value_len = config_file_cache_len(val_len);
   conf->flags     |= CONF_FILE_FLG_MODIFIED;
   if (conf->tail)
      conf->tail->next = entry;
   else
      conf->entries    = entry;
   conf->tail       = entry;
   /* Reuse the full key hash from the lookup, even for long keys. */
   config_index_put(&conf->entries_map, hash, entry, true);
}

void config_set_string(config_file_t *conf, const char *key, const char *val)
{
   config_set_string_len(conf, key, val, 0);
}

void config_unset(config_file_t *conf, const char *key)
{
   uint32_t hash, slot;
   struct config_entry_list *entry;

   if (!conf || !key || !conf->entries_map || !conf->entries_map->count)
      return;

   hash = config_hash_span(key, strlen(key));
   if (!(entry = config_find_entry(conf, key, hash, &slot)))
      return;

   config_index_remove(conf->entries_map, slot);

   if (entry->key && !(entry->flags & CONF_ENTRY_FLG_KEY_BORROWED))
      free(entry->key);

   if (entry->value && !(entry->flags & CONF_ENTRY_FLG_VAL_BORROWED))
      free(entry->value);

   entry->key     = NULL;
   entry->value   = NULL;
   entry->key_len = 0;
   entry->value_len = 0;
   /* Clear string ownership and spare space together. POOLED
    * describes the entry struct itself, which stays in its block
    * (clearing it here made deinitialize free() a pool-interior
    * pointer - caught immediately by ASan in the borrowed-entry
    * lifecycle test). */
   entry->flags  &= (uint8_t)~(CONF_ENTRY_FLG_KEY_BORROWED
                             | CONF_ENTRY_FLG_VAL_BORROWED
                             | CONF_ENTRY_SPARE_MASK);
   conf->flags   |= CONF_FILE_FLG_MODIFIED;
}

void config_set_path(config_file_t *conf, const char *entry, const char *val)
{
#if defined(RARCH_CONSOLE) || !defined(RARCH_INTERNAL)
   config_set_string(conf, entry, val);
#else
   char buf[PATH_MAX_LENGTH];
   fill_pathname_abbreviate_special(buf, val, sizeof(buf));
   config_set_string(conf, entry, buf);
#endif
}

size_t config_set_double(config_file_t *conf, const char *key, double val)
{
   char buf[320];
#ifdef __cplusplus
   size_t _len = snprintf(buf, sizeof(buf), "%f", (float)val);
#elif defined(__STDC_VERSION__) && __STDC_VERSION__>=199901L
   size_t _len = snprintf(buf, sizeof(buf), "%lf", val);
#else
   size_t _len = snprintf(buf, sizeof(buf), "%f", (float)val);
#endif
   config_set_string_len(conf, key, buf, _len < sizeof(buf) ? _len : 0);
   return _len;
}

size_t config_set_float(config_file_t *conf, const char *key, float val)
{
   char buf[64];
   size_t _len = snprintf(buf, sizeof(buf), "%f", val);
   config_set_string_len(conf, key, buf, _len < sizeof(buf) ? _len : 0);
   return _len;
}

/* Three bits per decimal digit leaves room for the sign and NUL
 * with the two extra bytes. Write backwards to avoid a second pass. */
static size_t config_set_decimal(config_file_t *conf, const char *key,
      unsigned magnitude, bool negative)
{
   char buf[sizeof(unsigned) * CHAR_BIT / 3 + 3];
   char *end = buf + sizeof(buf) - 1;
   char *p   = end;
   *p = '\0';
   do
   {
      *--p = (char)('0' + magnitude % 10);
      magnitude /= 10;
   } while (magnitude);
   if (negative)
      *--p = '-';
   config_set_string_len(conf, key, p, (size_t)(end - p));
   return (size_t)(end - p);
}

size_t config_set_int(config_file_t *conf, const char *key, int val)
{
   /* Negate in unsigned arithmetic so INT_MIN is representable. */
   return config_set_decimal(conf, key,
         val < 0 ? 0u - (unsigned)val : (unsigned)val, val < 0);
}

size_t config_set_uint(config_file_t *conf, const char *key, unsigned int val)
{
   return config_set_decimal(conf, key, val, false);
}

size_t config_set_hex(config_file_t *conf, const char *key, unsigned val)
{
   char buf[(sizeof(unsigned) * CHAR_BIT + 3) / 4 + 1];
   char *end = buf + sizeof(buf) - 1;
   char *p   = end;
   *p = '\0';
   do
   {
      *--p = "0123456789abcdef"[val & 15];
      val >>= 4;
   } while (val);
   config_set_string_len(conf, key, p, (size_t)(end - p));
   return (size_t)(end - p);
}

size_t config_set_uint64(config_file_t *conf, const char *key, uint64_t val)
{
   /* At most 20 decimal digits plus the terminator. Keep the
    * ordinary int setters on their native-width division path. */
   char buf[21];
   char *end = buf + sizeof(buf) - 1;
   char *p   = end;
   *p = '\0';
   do
   {
      *--p = (char)('0' + val % 10);
      val /= 10;
   } while (val);
   config_set_string_len(conf, key, p, (size_t)(end - p));
   return (size_t)(end - p);
}

size_t config_set_char(config_file_t *conf, const char *key, char val)
{
   char buf[2];
   buf[0] = val;
   buf[1] = '\0';
   /* Like %c, count a NUL as one output byte even though the
    * resulting config value is an empty string. */
   config_set_string_len(conf, key, buf, val ? 1 : 0);
   return 1;
}

/**
 * config_file_dump:
 *
 * Dump the current config to an already opened file.
 * Does not close the file.
 **/
/* Buffered line assembly for config_file_dump.  The previous dump
 * issued two-argument fprintf calls per entry (plus one per
 * reference and include line); with stdio buffering the write
 * itself was cheap, but format parsing per line dominated the save
 * path.  Lines are assembled with memcpy at lengths that are
 * already known and flushed with fwrite; output is byte-identical
 * with quotes and trailing backslashes escaped below. */
struct config_file_text
{
   char *data;
   size_t len;
   size_t cap;
   bool failed;
};

struct config_file_dump_buf
{
   FILE *file;                    /* or NULL, for @text */
   struct config_file_text *text;
   size_t fill;
   char data[4096];
};

static void config_file_dump_out(struct config_file_dump_buf *b,
      const char *s, size_t _len)
{
   struct config_file_text *t = b->text;
   if (b->file)
   {
      fwrite(s, 1, _len, b->file);
      return;
   }
   if (t->failed)
      return;
   if (_len >= t->cap - t->len)
   {
      char *data;
      size_t cap = t->cap < 16384 ? 16384 : t->cap;
      while (_len >= cap - t->len && cap <= ((size_t)-1) / 2)
         cap    *= 2;
      if (_len >= cap - t->len || !(data = (char*)realloc(t->data, cap)))
      {
         t->failed = true;
         return;
      }
      t->data    = data;
      t->cap     = cap;
   }
   memcpy(t->data + t->len, s, _len);
   t->len         += _len;
   t->data[t->len] = '\0';
}

static void config_file_dump_flush(struct config_file_dump_buf *b)
{
   if (b->fill)
   {
      config_file_dump_out(b, b->data, b->fill);
      b->fill = 0;
   }
}

static void config_file_dump_put(struct config_file_dump_buf *b,
      const char *s, size_t _len)
{
   /* Anything larger than the buffer goes out directly */
   if (_len >= sizeof(b->data))
   {
      config_file_dump_flush(b);
      config_file_dump_out(b, s, _len);
      return;
   }
   if (b->fill + _len > sizeof(b->data))
      config_file_dump_flush(b);
   memcpy(b->data + b->fill, s, _len);
   b->fill += _len;
}

/* config_take_string() hands its caller the value and leaves the
 * entry keyed but valueless, with the length cache cleared - the
 * measuring fallback in config_file_dump_entry() would walk NULL.
 * Entries from an '#include' are not ours to write back, and the
 * parser can produce a keyless node. */
#define CONFIG_FILE_ENTRY_SERIALISABLE(e) \
   (!(e)->readonly && (e)->key && (e)->value)

/* Quotes often occur in clusters. Check one word before handing
 * a longer search to libc. Subtracting one per byte marks zero
 * bytes after XOR. A borrow can only affect higher bytes, so on
 * little-endian hosts the first marked byte is an exact match. */
static const char *config_file_next_quote(const char *v, const char *end)
{
   const size_t one = 1;
   if (*(const unsigned char*)&one && (size_t)(end - v) >= sizeof(size_t))
   {
      const size_t ones = (size_t)-1 / 255;
      size_t x;
      memcpy(&x, v, sizeof(x));
      x ^= ones * '"';
      x = (x - ones) & ~x & (ones * 0x80);
      if (x)
         return v + compat_ctz_u64(x) / 8;
      v += sizeof(x);
   }
   return (const char*)memchr(v, '"', (size_t)(end - v));
}

/* A value goes out as it is, but for its quotes: each is escaped with a
 * backslash, and a run of backslashes before one, or at the end of the
 * value, is doubled, so the run cannot be read as escaping the quote
 * after it. Other backslashes (e.g. in Windows paths) stay single.
 * The caller supplies the first quote (NULL if none) so we never
 * search the prefix again, even if a short copy was interrupted. */
static void config_file_dump_value(struct config_file_dump_buf *b,
      const char *v, size_t len, const char *q)
{
   const char *end = v + len;
   const char *run;
   while (q)
   {
      size_t span = (size_t)(q - v);
      size_t n = 0;
      while (q - n > v && *(q - n - 1) == '\\')
         n++;
      /* Reserve the text and escaped quote together when there
       * are no backslashes to double and both fit in this block. */
      if (!n && span + 2 <= sizeof(b->data) - b->fill)
      {
         char *dst = b->data + b->fill;
         if (span)
            memcpy(dst, v, span);
         memcpy(dst + span, "\\\"", 2);
         b->fill += span + 2;
      }
      else
      {
         config_file_dump_put(b, v, span);
         if (n)
            config_file_dump_put(b, q - n, n);
         config_file_dump_put(b, "\\\"", 2);
      }
      v = q + 1;
      if (v == end)
         return;
      q = *v == '"' ? v : config_file_next_quote(v, end);
   }
   config_file_dump_put(b, v, (size_t)(end - v));
   run = end;
   while (run > v && run[-1] == '\\')
      run--;
   if (run != end)
      config_file_dump_put(b, run, (size_t)(end - run));
}

static void config_file_dump_entry(struct config_file_dump_buf *b,
      const struct config_entry_list *e)
{
   size_t key_len = e->key_len ? e->key_len : strlen(e->key);
   size_t val_len = e->value_len ? e->value_len : strlen(e->value);
   const char *q;

   /* Write the prefix once when the unescaped line fits. For short
    * values, check for quotes while copying. Only advance fill past
    * the value on success so the escape path can overwrite it. */
   if (key_len < sizeof(b->data) && val_len < sizeof(b->data)
         && key_len + val_len + 6 <= sizeof(b->data) - b->fill
         && (!val_len || e->value[val_len - 1] != '\\'))
   {
      char *dst = b->data + b->fill;
      char *out = dst + key_len + 4;
      memcpy(dst, e->key, key_len);
      memcpy(dst + key_len, " = \"", 4);
      b->fill += key_len + 4;
      if (val_len <= 8)
      {
         size_t i;
         for (i = 0; i < val_len; i++)
         {
            if (e->value[i] == '"')
            {
               q = e->value + i;
               goto escaped;
            }
            out[i] = e->value[i];
         }
      }
      else
      {
         q = (const char*)memchr(e->value, '"', val_len);
         if (q)
            goto escaped;
         memcpy(out, e->value, val_len);
      }
      memcpy(out + val_len, "\"\n", 2);
      b->fill += val_len + 2;
      return;
   }
   else
   {
      config_file_dump_put(b, e->key, key_len);
      config_file_dump_put(b, " = \"", 4);
      q = (const char*)memchr(e->value, '"', val_len);
   }
escaped:
   config_file_dump_value(b, e->value, val_len, q);
   config_file_dump_put(b, "\"\n", STRLEN_CONST("\"\n"));
}

static void config_file_dump_line(struct config_file_dump_buf *b,
      const char *prefix, size_t prefix_len,
      const char *body,   size_t body_len,
      const char *suffix, size_t suffix_len)
{
   config_file_dump_put(b, prefix, prefix_len);
   config_file_dump_put(b, body,   body_len);
   config_file_dump_put(b, suffix, suffix_len);
}

/* Return zero when no sorting is needed. Keep this walk separate
 * from the writer so the counter can stay in a register across
 * comparisons. After the first inversion only the count matters. */
static CONFIG_FILE_NOINLINE size_t config_file_sort_count(
      const struct config_entry_list *list)
{
   const char *prev = NULL;
   size_t n = 0;
   for (; list; list = list->next)
   {
      if (!CONFIG_FILE_ENTRY_SERIALISABLE(list))
         continue;
      n++;
      if (prev && strcasecmp(prev, list->key) > 0)
         break;
      prev = list->key;
   }
   if (!list)
      return 0;
   for (list = list->next; list; list = list->next)
      if (CONFIG_FILE_ENTRY_SERIALISABLE(list))
         n++;
   return n;
}

static bool config_file_dump_to(config_file_t *conf, FILE *file,
      struct config_file_text *text, bool sort)
{
   /* The dump buffer carries 4 KiB of data inline; heap-held because
    * dumps run from task handlers -- the same lesson config_file_write
    * already learned with its stdio buffer (and that tools/stack_budget.py
    * now keeps: 4 KiB is twice the frame budget). */
   struct config_file_dump_buf *buf = NULL;
   struct config_entry_list       *list = NULL;
   const struct config_entry_list **ents = NULL;
   size_t n = 0;
   struct config_include_list *includes = conf->includes;
   size_t ref_offset = 0;

   if (sort)
   {
      n = config_file_sort_count(conf->entries);
      if (n)
      {
         /* The largest right run is either the final remainder
          * or half the last full left run. Reuse its scratch space
          * for buffered output once sorting is complete. Keep the
          * sorted pointers beyond both, aligned in pointer slots. */
         size_t width = CONFIG_FILE_SORT_RUN;
         size_t scratch = 0;
         size_t slots = (sizeof(*buf) + sizeof(*ents) - 1) / sizeof(*ents);
         if (n > width)
         {
            while (width <= (n - 1) / 2)
               width *= 2;
            scratch = n - width;
            if (width > CONFIG_FILE_SORT_RUN && scratch < width / 2)
               scratch = width / 2;
         }
         if (slots < scratch)
            slots = scratch;
         if (CONFIG_FILE_SORT_ARRAY_OK && n <= (size_t)-1 / sizeof(*ents) - slots)
            buf = (struct config_file_dump_buf*)malloc((slots + n) * sizeof(*ents));
         if (buf)
         {
            size_t i = 0;
            const struct config_entry_list **work =
                  (const struct config_entry_list**)(void*)buf;
            ents = work + slots;
            for (list = conf->entries; list; list = list->next)
               if (CONFIG_FILE_ENTRY_SERIALISABLE(list))
                  ents[i++] = list;
            config_file_sort_entries(ents, n, work);
         }
      }
   }

   /* Returning void here meant an allocation failure wrote nothing,
    * left ferror() clean, and let config_file_write() rename its
    * empty temporary over a good config - then clear the modified
    * flag, so nothing retried.  The caller has to be able to tell
    * "wrote nothing" from "wrote everything". */
   if (!buf)
   {
      buf = (struct config_file_dump_buf*)malloc(sizeof(*buf));
      if (!buf)
         return false;
      if (n)
         conf->entries = config_file_sort_list_in_place(
               conf->entries, &conf->tail);
   }
   buf->file = file;
   buf->text = text;
   buf->fill = 0;

   while (conf->references && ref_offset < conf->references->used)
   {
      char *path = (char*)(conf->references + 1) + ref_offset;
      size_t len = strlen(path);
      pathname_make_slashes_portable(path);
      config_file_dump_line(buf,
            "#reference \"", STRLEN_CONST("#reference \""),
            path, len,
            "\"\n", STRLEN_CONST("\"\n"));
      ref_offset += len + 1;
   }

   if (ents)
   {
      size_t i;
      for (i = 0; i < n; i++)
         config_file_dump_entry(buf, ents[i]);
   }
   else
   {
      for (list = conf->entries; list; list = list->next)
         if (CONFIG_FILE_ENTRY_SERIALISABLE(list))
            config_file_dump_entry(buf, list);
   }

   /* Config files are read from the top down - if
    * duplicate entries are found then the topmost
    * one in the list takes precedence. This means
    * '#include' directives must go *after* individual
    * config entries, otherwise they will override
    * any custom-set values */
   while (includes)
   {
      const struct config_include_path *paths =
            (const struct config_include_path*)(includes + 1);
      const char *path = includes->path;
      size_t len = includes->len ? includes->len : strlen(path);
      unsigned i = 0;
      for (;;)
      {
         config_file_dump_line(buf,
               "#include \"", STRLEN_CONST("#include \""),
               path, len, "\"\n", STRLEN_CONST("\"\n"));
         if (++i == includes->used)
            break;
         path = paths[i - 1].path;
         len  = paths[i - 1].len;
      }
      includes = includes->next;
   }

   config_file_dump_flush(buf);
   free(buf);
   return file ? !ferror(file) : !text->failed;
}

bool config_file_dump(config_file_t *conf, FILE *file, bool sort)
{
   return config_file_dump_to(conf, file, NULL, sort);
}

char *config_file_dump_string(config_file_t *conf, bool sort, size_t *len)
{
   struct config_file_text text;
   memset(&text, 0, sizeof(text));
   if (!config_file_dump_to(conf, NULL, &text, sort))
   {
      free(text.data);
      return NULL;
   }
   /* One with nothing in it */
   if (!text.data && !(text.data = (char*)calloc(1, 1)))
      return NULL;
   *len = text.len;
   return text.data;
}


/**
 * config_get_entry_list_head:
 *
 * Leaf function.
 **/
bool config_get_entry_list_head(config_file_t *conf,
      struct config_file_entry *entry)
{
   const struct config_entry_list *head = conf->entries;

   if (!head)
      return false;

   entry->key   = head->key;
   entry->value = head->value;
   entry->next  = head->next;
   return true;
}

/**
 * config_get_entry_list_next:
 *
 * Leaf function.
 **/
bool config_get_entry_list_next(struct config_file_entry *entry)
{
   const struct config_entry_list *next = entry->next;

   if (!next)
      return false;

   entry->key   = next->key;
   entry->value = next->value;
   entry->next  = next->next;
   return true;
}
