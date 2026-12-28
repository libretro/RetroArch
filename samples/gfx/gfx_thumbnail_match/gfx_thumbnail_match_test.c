/* Thumbnail name matching (gfx/gfx_thumbnail_match.c).
 *
 *   gfx_thumbnail_match_test FIXTURES CASES
 *      the parser, fold and API checks, then every line of CASES
 *      (format at the top of cases.txt) against FIXTURES/<system>.index
 *   gfx_thumbnail_match_test --measure NAMES SYSTEM...
 *      leave-one-out over NAMES/<SYSTEM>.index; local only
 *   gfx_thumbnail_match_test --measure-strict NAMES SYSTEM...
 *      the same, each name kept to its own region
 *   gfx_thumbnail_match_test --steps NAMES SYSTEM...
 *      the stepped finalize against qsort over NAMES/<SYSTEM>.index;
 *      local only */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../../gfx/gfx_thumbnail_match.c"

/* The region find_first keeps a strict query to, as the engine takes
 * it from the first query with one. */
static bool gtm_want_of(struct gtm_want *w, struct gtm_query_slot *p,
      const char *query)
{
   size_t len = strlen(query);
   w->src     = query;
   w->len     = len;
   w->region  = 0;
   w->flags   = 0;
   if (!len || len >= GTM_NAME_MAX)
      return false;
   gtm_parse_query(p, query, len);
   w->region = p->parsed.region;
   w->flags  = p->parsed.flags;
   return (w->flags & (GTM_WEST | GTM_EAST)) != 0;
}

#define PATH_LEN 1024

struct names
{
   char **v;
   size_t count;
   size_t cap;
};

static const char *const tier_names[] = { "t0", "t2", "t2b", "t3", "t3b" };

static int failures = 0;

static bool names_push(struct names *l, const char *s, size_t n)
{
   char *copy;
   if (l->count == l->cap)
   {
      size_t cap = l->cap ? l->cap * 2 : 64;
      char **v   = (char**)realloc(l->v, cap * sizeof(*v));
      if (!v)
         return false;
      l->v   = v;
      l->cap = cap;
   }
   if (!(copy = (char*)malloc(n + 1)))
      return false;
   memcpy(copy, s, n);
   copy[n]          = '\0';
   l->v[l->count++] = copy;
   return true;
}

static void names_free(struct names *l)
{
   size_t i;
   for (i = 0; i < l->count; i++)
      free(l->v[i]);
   free(l->v);
   l->v     = NULL;
   l->count = 0;
   l->cap   = 0;
}

/* git's C-quoted path: "Named_Boxarts/Pok\303\251mon.png", \" \\ \t ... */
static size_t unquote(const char *s, size_t n, char *out)
{
   size_t i;
   size_t o = 0;
   if (n < 2 || s[0] != '"' || s[n - 1] != '"')
   {
      memcpy(out, s, n);
      return n;
   }
   for (i = 1; i < n - 1; i++)
   {
      unsigned c = (unsigned char)s[i];
      if (c == '\\' && i + 1 < n - 1)
      {
         c = (unsigned char)s[++i];
         if (c >= '0' && c <= '7' && i + 2 < n - 1)
         {
            c  = ((c - '0') << 6) | ((unsigned)(s[i + 1] - '0') << 3)
               | (unsigned)(s[i + 2] - '0');
            i += 2;
         }
         else if (c == 'n')
            c = '\n';
         else if (c == 't')
            c = '\t';
         else if (c == 'r')
            c = '\r';
         else if (c == 'a')
            c = '\a';
         else if (c == 'b')
            c = '\b';
         else if (c == 'f')
            c = '\f';
         else if (c == 'v')
            c = '\v';
      }
      out[o++] = (char)(c & 0xFF);
   }
   return o;
}

/* The names in one folder (type) of a `git ls-tree -r --name-only` list. */
static bool parse_index(const char *buf, size_t len, const char *type,
      struct names *out)
{
   size_t tlen   = strlen(type);
   const char *p = buf;
   const char *e = buf + len;
   char *line    = (char*)malloc(len + 1);
   bool ok       = (line != NULL);
   while (ok && p < e)
   {
      const char *nl = (const char*)memchr(p, '\n', (size_t)(e - p));
      const char *le = nl ? nl : e;
      size_t n;
      if (le > p && le[-1] == '\r')
         le--;
      n = unquote(p, (size_t)(le - p), line);
      if (     n > tlen + 1 && !memcmp(line, type, tlen) && line[tlen] == '/'
            && !memchr(line + tlen + 1, '/', n - tlen - 1))
         ok = names_push(out, line + tlen + 1, n - tlen - 1);
      p = nl ? nl + 1 : e;
   }
   free(line);
   return ok;
}

static char *load_file(const char *path, size_t *len)
{
   FILE *f   = fopen(path, "rb");
   char *buf = NULL;
   long size = 0;
   if (!f)
      return NULL;
   if (     fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) >= 0
         && fseek(f, 0, SEEK_SET) == 0
         && (buf = (char*)malloc((size_t)size + 1)))
   {
      *len      = fread(buf, 1, (size_t)size, f);
      buf[*len] = '\0';
   }
   fclose(f);
   return buf;
}

static bool load_names(const char *dir, const char *system, struct names *l)
{
   char path[PATH_LEN];
   char *buf;
   size_t len = 0;
   bool ok;
   if (strlen(dir) + strlen(system) + 8 > sizeof(path))
      return false;
   strcpy(path, dir);
   strcat(path, "/");
   strcat(path, system);
   strcat(path, ".index");
   if (!(buf = load_file(path, &len)))
      return false;
   ok = parse_index(buf, len, "Named_Boxarts", l);
   free(buf);
   return ok;
}

static void test_parser(void)
{
   static const char text[] =
      ".gitignore\n"
      "Named_Boxarts/Tetris (USA).png\r\n"
      "\"Named_Boxarts/Pok\\303\\251mon - Red Version (USA, Europe) (SGB Enhanced).png\"\n"
      "\"Named_Boxarts/Say \\\"Hi\\\" \\\\ Bye.png\"\n"
      "Named_Snaps/Tetris (USA).png\n"
      "\"Named_Boxarts/Named_Boxarts/Pop\\342\\200\\231n TwinBee (USA).png\"\n"
      "Named_Boxarts/Last (Japan).png";
   static const char *const want[] = {
      "Tetris (USA).png",
      "Pok\303\251mon - Red Version (USA, Europe) (SGB Enhanced).png",
      "Say \"Hi\" \\ Bye.png",
      "Last (Japan).png" };
   struct names l;
   size_t i;
   memset(&l, 0, sizeof(l));
   if (!parse_index(text, sizeof(text) - 1, "Named_Boxarts", &l))
   {
      printf("[FAIL] index parser: out of memory\n");
      failures++;
   }
   else if (l.count != GTM_COUNT(want))
   {
      printf("[FAIL] index parser: %u names, want %u\n",
            (unsigned)l.count, (unsigned)GTM_COUNT(want));
      failures++;
   }
   else
      for (i = 0; i < l.count; i++)
         if (strcmp(l.v[i], want[i]))
         {
            printf("[FAIL] index parser: got \"%s\", want \"%s\"\n",
                  l.v[i], want[i]);
            failures++;
         }
   names_free(&l);
}

static void test_query_lengths(void)
{
   static char oversized[65538];
   static char longest[GTM_NAME_MAX];
   const char *names[] = { oversized, longest, NULL, "", longest };
   gfx_thumbnail_match_query_t *q = gfx_thumbnail_match_query_new();
   /* A premature uint16_t cast would turn 65537 into a valid length. */
   memset(oversized, 'x', sizeof(oversized) - 1);
   memset(longest, 'x', sizeof(longest) - 1);
   longest[sizeof(longest) - 1] = '\0';
   if (!gfx_thumbnail_match_query_set(q, names, GTM_COUNT(names), false)
         || gfx_thumbnail_match_query_is_exact(q, 0, "x.png")
         || q->lens[0] || q->lens[2] || q->lens[3]
         || q->lens[1] != sizeof(longest) - 1 || q->same[4] != 1)
   {
      printf("[FAIL] query length bounds and duplicates\n");
      failures++;
   }
   gfx_thumbnail_match_query_free(q);
}

static void test_fold(void)
{
   static struct gtm_parse parsed;
   static const char tagged[] = "Fight, The [!] (USA)";
   char expanded[GTM_NAME_MAX];
   static const char *const cases[][2] = {
      { "Legend of Zelda, The - Ocarina of Time (USA)",
        "the legend of zelda ocarina of time usa" },
      { "Zelda, The", "the zelda" },
      { "Pok\303\251mon - Red Version", "pokemon red version" },
      { "Stra\303\237e", "strasse" },
      { "\303\206gis", "aegis" },
      { "Bump 'n' Jump (USA)", "bump n jump usa" },
      { "Pop\342\200\231n TwinBee", "popn twinbee" },
      { "Mr. Do!", "mr do" },
      { "Advanced Dungeons _ Dragons", "advanced dungeons dragons" },
      { "Itchy & Scratchy Game, The (USA)", "the itchy scratchy game usa" },
      { "Itchy _ Scratchy Game, The (USA)", "the itchy scratchy game usa" },
      { "Ren & Stimpy Show, The - Fire Dogs (USA)",
        "the ren stimpy show fire dogs usa" },
      { "Ren _ Stimpy Show, The - Fire Dogs (USA)",
        "the ren stimpy show fire dogs usa" },
      { "Duel, The: Test Drive II (Accolade Inc)",
        "the duel test drive ii accolade inc" },
      { "Duel, The_ Test Drive II (Accolade Inc)",
        "the duel test drive ii accolade inc" },
      { "Tetris\302\262 (USA)", "tetris2 usa" },
      { "Tetris2 (USA)", "tetris2 usa" },
      { "\302\271x\302\263", "1x3" },
      { "Ranma \302\275", "ranma 1 2" },
      { "Ranma\302\275 (Japan)", "ranma 1 2 japan" },
      { "\302\274\302\276", "1 4 3 4" },
      { "  Spaced   Out  ", "spaced out" },
      { "\343\203\206\343\203\210\343\203\252\343\202\271 (Japan)",
        "\343\203\206\343\203\210\343\203\252\343\202\271 japan" },
      { "Mega Man X", "mega man x" },
      { "Final Fantasy II", "final fantasy ii" },
      { "Super Mario Bros. 3 (USA) (Rev 1)", "super mario bros 3 usa rev 1" },
      { "", "" } };
   char out[64];
   size_t i;
   gtm_parse_stem(&parsed, tagged, sizeof(tagged) - 1);
   if (strcmp(parsed.key, "the fight usa") || parsed.tlen != 9
         || strcmp(parsed.loose, "fight usa") || parsed.ltlen != 5
         || parsed.region != GTM_USA)
   {
      printf("[FAIL] mixed tag boundary for both title folds and region\n");
      failures++;
   }
   gtm_parse_stem(&parsed, "The (USA)", sizeof("The (USA)") - 1);
   if (parsed.ltlen || strcmp(parsed.loose, "usa"))
   {
      printf("[FAIL] dropped title left a space before tags\n");
      failures++;
   }
   /* Fractions expand to three bytes plus a separator. The first
    * fold fills its buffer but the loose title leaves room for Japan. */
   for (i = 0; i < 800; i += 4)
      memcpy(expanded + i, "The ", 4);
   memcpy(expanded + i, "X (", 3);
   for (i += 3; i < 1003; i += 2)
      memcpy(expanded + i, "\302\275", 2);
   strcpy(expanded + i, ") (Japan)");
   gtm_parse_stem(&parsed, expanded, strlen(expanded));
   if (parsed.key_len != sizeof(parsed.key) - 1
         || !strstr(parsed.loose, " japan"))
   {
      printf("[FAIL] truncated key lost loose tags\n");
      failures++;
   }
   {
      const char *multi = "Game (Zulu Soft) (Alpha Soft)";
      const char *ordered = "Game (Alpha Soft) (Alpha Soft) (Zulu Soft)";
      const char *partial = "Game (Alpha Soft) (Zulu Soft) (Bravo Soft)";
      const char *single = "Game (USA) (Zulu Soft) [!]";
      gtm_parse_stem(&parsed, multi, strlen(multi));
      if (strcmp(gtm_identity_key(&parsed), "alpha soft\001zulu soft"))
      {
         printf("[FAIL] sorted identity tags\n");
         failures++;
      }
      gtm_parse_stem(&parsed, ordered, strlen(ordered));
      if (gtm_identity_key(&parsed) != parsed.tagbuf
            || strcmp(parsed.tagbuf, "alpha soft\001alpha soft\001zulu soft")
            || parsed.ident_len != strlen(parsed.tagbuf))
      {
         printf("[FAIL] join ordered and duplicate tags in place\n");
         failures++;
      }
      gtm_parse_stem(&parsed, partial, strlen(partial));
      if (strcmp(gtm_identity_key(&parsed), "alpha soft\001bravo soft\001zulu soft"))
      {
         printf("[FAIL] reorder tags after a sorted prefix\n");
         failures++;
      }
      gtm_parse_stem(&parsed, single, strlen(single));
      if (gtm_identity_key(&parsed) != parsed.tagbuf
            || parsed.ident_len != strlen("zulu soft")
            || strcmp(gtm_identity_key(&parsed), "zulu soft"))
      {
         printf("[FAIL] borrow lone identity after multiple tags\n");
         failures++;
      }
   }
   gtm_parse_stem(&parsed, "Fight", 5);
   if (parsed.region || parsed.ident_len || *gtm_identity_key(&parsed)
         || parsed.tlen != 5 || parsed.ltlen != 5
         || strcmp(parsed.key, "fight") || strcmp(parsed.loose, "fight"))
   {
      printf("[FAIL] untagged title after mixed tags\n");
      failures++;
   }
   /* Reorder unequal spans with the final NUL at the buffer limit. */
   {
      char full[sizeof(parsed.tagbuf)];
      const char *first = "alpha";
      memset(full, 'z', sizeof(full));
      gtm_identity(&parsed, full, full + sizeof(full) - 7, true);
      gtm_identity(&parsed, first, first + 5, true);
      gtm_join_identity(&parsed);
      if (parsed.tag_len != sizeof(full) || parsed.ident_len != sizeof(full) - 1
            || memcmp(gtm_identity_key(&parsed), "alpha\001", 6)
            || memcmp(gtm_identity_key(&parsed) + 6, full, sizeof(full) - 7)
            || gtm_identity_key(&parsed)[sizeof(full) - 1])
      {
         printf("[FAIL] reorder full identity buffer\n");
         failures++;
      }
      gtm_parse_stem(&parsed, full, sizeof(full));
      if (parsed.key_len != sizeof(parsed.key) - 1
            || parsed.loose_len != sizeof(parsed.loose) - 1
            || parsed.tlen != parsed.key_len || parsed.ltlen != parsed.loose_len)
      {
         printf("[FAIL] truncated title lengths\n");
         failures++;
      }
   }
   for (i = 0; i < GTM_COUNT(cases); i++)
   {
      size_t n = gfx_thumbnail_match_fold(cases[i][0], out, sizeof(out));
      if (strcmp(out, cases[i][1]) || n != strlen(cases[i][1]))
      {
         printf("[FAIL] fold \"%s\": got \"%s\", want \"%s\"\n",
               cases[i][0], out, cases[i][1]);
         failures++;
      }
   }
   if (     gfx_thumbnail_match_fold("Tetris (USA)", out, 5) != 4
         || strcmp(out, "tetr"))
   {
      printf("[FAIL] fold into 5 bytes: got \"%s\"\n", out);
      failures++;
   }
   if (gfx_thumbnail_match_fold(NULL, out, sizeof(out)) || out[0])
   {
      printf("[FAIL] fold of NULL is not empty\n");
      failures++;
   }
}

static void expect(const gfx_thumbnail_match_index_t *idx,
      const char *const *queries, size_t count, bool other_regions,
      enum gfx_thumbnail_match_status want, const char *want_name)
{
   const char *out  = "unset";
   const char *last = (count && queries[count - 1]) ? queries[count - 1] : "-";
   enum gfx_thumbnail_match_status st = gfx_thumbnail_match_find_first(idx,
         queries, count, other_regions, &out);
   if (st != want || (want_name ? !out || strcmp(out, want_name) : out != NULL))
   {
      printf("[FAIL] find_first%s up to \"%s\": status %d (%s), want %d (%s)\n",
            other_regions ? "" : " strict", last, (int)st,
            out ? out : "null", (int)want, want_name ? want_name : "null");
      failures++;
   }
}

static void test_name_growth(void)
{
   gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
   unsigned pass, i;
   if (!idx)
   {
      failures++;
      return;
   }
   /* Cross two growth boundaries, then merge the same names in
    * another artwork folder without losing the original type. */
   for (pass = 0; pass < 2; pass++)
      for (i = 0; i < 600; i++)
      {
         char name[64];
         sprintf(name, "Game.v1.%u%s", i, i & 1 ? ".JPEG" : ".png");
         if (!gfx_thumbnail_match_index_add_types(idx, name, 1u << pass)
               || idx->count != (pass ? 600 : i + 1)
               || gtm_name_length(&idx->recs[i]) != strlen(name)
               || GTM_TYPES(&idx->recs[i]) != (pass ? 3u : 1u))
         {
            printf("[FAIL] name table growth at %s pass %u\n", name, pass);
            failures++;
            gfx_thumbnail_match_index_free(idx);
            return;
         }
         if (!pass && (i == 255 || i == 511))
         {
            size_t cap = idx->names_cap;
            if (!gfx_thumbnail_match_index_add_types(idx, name, 2)
                  || idx->names_cap != cap || idx->count != i + 1
                  || GTM_TYPES(&idx->recs[i]) != 3u)
            {
               printf("[FAIL] duplicate at half load: %s\n", name);
               failures++;
            }
         }
         if (!pass && !i && (idx->names || idx->names_cap
                  || !gfx_thumbnail_match_index_add_types(idx, name, 2)
                  || idx->names || idx->count != 1 || GTM_TYPES(idx->recs) != 3
                  || idx->recs != &idx->work.first))
         {
            printf("[FAIL] first duplicate allocated a name table\n");
            failures++;
         }
      }
   gfx_thumbnail_match_index_free(idx);
}

/* Different keys can have identical order. Binary search must still
 * compare the loose spans when the pointer array has been released. */
static void test_shared_order(void)
{
   gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
   const char *found = NULL;
   unsigned i;
   if (!idx)
      goto fail;
   for (i = 0; i < 32; i++)
   {
      char name[32];
      sprintf(name, "Game Name %02u.png", i);
      if (!gfx_thumbnail_match_index_add(idx, name))
         goto fail;
   }
   gfx_thumbnail_match_index_finalize(idx);
   if (!idx->distinct_loose || idx->by_loose || idx->owns_loose
         || gfx_thumbnail_match_find(idx, "GameName17", &found)
               != GFX_THUMBNAIL_MATCH_FOUND
         || !found || strcmp(found, "Game Name 17.png"))
      goto fail;
   gfx_thumbnail_match_index_free(idx);
   return;
fail:
   printf("[FAIL] shared loose order lookup\n");
   failures++;
   gfx_thumbnail_match_index_free(idx);
}

static void test_pool_boundary(void)
{
   gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
   struct gtm_pool *first;
   if (!idx || gtm_pool_add(idx, "a", 1) != idx->inline_text || idx->pool)
      goto fail;
   idx->inline_used = sizeof(idx->inline_text) - 2;
   if (!gtm_pool_add(idx, "z", 1) || idx->pool
         || idx->inline_used != sizeof(idx->inline_text)
         || !gtm_pool_add(idx, "a", 1) || !idx->pool
         || idx->pool_capacity != GTM_POOL_FIRST)
      goto fail;
   first = idx->pool;
   idx->pool_used = idx->pool_capacity - 2;
   if (!gtm_pool_add(idx, "b", 1) || idx->pool != first
         || idx->pool_used != idx->pool_capacity
         || !gtm_pool_add(idx, "c", 1) || idx->pool->next != first
         || idx->pool_capacity != 20 * 1024 || idx->pool_used != 2)
      goto fail;
   /* The main key fits here alone. Both non-suffix strings must move
    * with it so the offsets remain valid after the block changes. */
   {
      struct gtm_parse parsed;
      struct gtm_rec rec;
      static const char stem[] = "Game II (Zulu Soft) (Alpha Soft)";
      gtm_parse_stem(&parsed, stem, sizeof(stem) - 1);
      first = idx->pool;
      idx->pool_used = idx->pool_capacity - parsed.key_len - 1;
      if (!gtm_store_keys(idx, &rec, &parsed) || idx->pool->next != first
            || idx->pool_capacity != 40 * 1024
            || rec.key != (const char*)(idx->pool + 1)
            || strcmp(rec.key, parsed.key)
            || strcmp(GTM_LOOSE(&rec), parsed.loose)
            || strcmp(GTM_IDENT(&rec), gtm_identity_key(&parsed)))
         goto fail;
   }
   idx->pool_used = idx->pool_capacity;
   if (!gtm_pool_add(idx, "d", 1) || idx->pool_capacity != GTM_POOL_BLOCK
         || strcmp((const char*)(first + 1), "c"))
      goto fail;
   gfx_thumbnail_match_index_free(idx);
   return;
fail:
   printf("[FAIL] string pool boundary\n");
   failures++;
   gfx_thumbnail_match_index_free(idx);
}

static void test_stem_hash(void)
{
   static const char stem[] = "Game II (USA) (Zulu Soft)";
   char shifted[sizeof(stem) + 3];
   size_t len, offset;
   for (len = 1; len < sizeof(stem); len++)
      for (offset = 0; offset < 4; offset++)
      {
         memset(shifted, '!', sizeof(shifted));
         memcpy(shifted + offset, stem, len);
         if (gtm_hash(shifted + offset, len) != gtm_hash(stem, len))
         {
            printf("[FAIL] stem hash depends on alignment or suffix\n");
            failures++;
            return;
         }
      }
}

static void test_shared_stems(void)
{
   gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
   const char *jpg = "Game II (Zulu Soft) (USA).jpg";
   const char *png = "Game II (Zulu Soft) (USA).png";
   const char *found = NULL;
   unsigned i;
   if (!idx || !gfx_thumbnail_match_index_add_types(idx, jpg, 1))
      goto fail;
   for (i = 1; i < 256; i++)
   {
      char name[32];
      sprintf(name, "Other%u.png", i);
      if (!gfx_thumbnail_match_index_add(idx, name))
         goto fail;
   }
   /* Grow both arrays while adding an extension variant. */
   if (!gfx_thumbnail_match_index_add_types(idx, png, 2)
         || !gfx_thumbnail_match_index_add_types(idx, png, 4)
         || idx->count != 257 || GTM_TYPES(idx->recs) != 1
         || GTM_TYPES(&idx->recs[256]) != 6
         || idx->recs[0].key != idx->recs[256].key
         || GTM_LOOSE(&idx->recs[0]) != GTM_LOOSE(&idx->recs[256])
         || GTM_IDENT(&idx->recs[0]) != GTM_IDENT(&idx->recs[256]))
      goto fail;
   gfx_thumbnail_match_index_finalize(idx);
   if (gfx_thumbnail_match_find(idx, "Game II (Zulu Soft) (USA)", &found)
         != GFX_THUMBNAIL_MATCH_FOUND || !found || strcmp(found, png))
      goto fail;
   gfx_thumbnail_match_index_free(idx);
   idx = gfx_thumbnail_match_index_new();
   if (!idx || !gfx_thumbnail_match_index_add_types(idx, "Game.png", 1)
         || !gfx_thumbnail_match_index_add_types(idx, "Game.PNG", 2)
         || !gfx_thumbnail_match_index_add_types(idx, "Game.PNG", 4)
         || idx->count != 2 || GTM_TYPES(idx->recs) != 1
         || GTM_TYPES(&idx->recs[1]) != 6
         || strcmp(idx->recs[0].name, "Game.png")
         || strcmp(idx->recs[1].name, "Game.PNG")
         || idx->recs[0].key != idx->recs[1].key)
      goto fail;
   gfx_thumbnail_match_index_free(idx);
   return;
fail:
   printf("[FAIL] shared stems across index growth\n");
   failures++;
   gfx_thumbnail_match_index_free(idx);
}

static void test_single(void)
{
   static const char *const names[] = {
      "Tetris.png", "Tetris (Japan).jpg", "Tetris (USA) (Tengen) (Unl).png",
      "A Long Game Title That Spans Both Storage Areas (USA).png",
      "Game (USA) (Zulu Soft).png", "Game (Zulu Soft) (USA).png",
      "Game (Zulu Soft) (Alpha Soft).png",
      "The Fight (Japan).png", "The Big Fight (Europe).png",
      "Fight, The (Europe).png", "A_B.png", "readme.txt", ".png" };
   static const char *const labels[] = {
      "Tetris (USA)", "Tetris (Japan)", "The Fight", "A&B", "Other" };
   size_t i, j;
   for (i = 0; i < sizeof(names) / sizeof(*names); i++)
   {
      gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
      if (!idx || !gfx_thumbnail_match_index_add(idx, names[i]))
      {
         gfx_thumbnail_match_index_free(idx);
         failures++;
         return;
      }
      if (idx->count)
      {
         const struct gtm_rec *r = idx->recs;
         const struct gtm_parse *p = idx->parse;
         size_t offset = p->loose_len < p->key_len ? p->key_len - p->loose_len : 0;
         bool shared = !strcmp(p->key + offset, p->loose);
         bool suffix = p->ident_len && p->ident_len <= p->key_len
               && !strcmp(r->key + (p->key_len - p->ident_len), gtm_identity_key(p));
         size_t used = strlen(names[i]) + 1 + p->key_len + 1
               + (shared ? 0 : p->loose_len + 1)
               + (p->ident_len && !suffix ? p->ident_len + 1 : 0);
         if ((r->key + offset == GTM_LOOSE(r)) != shared
               || (idx->pool != NULL) != (used > sizeof(idx->inline_text))
               || idx->inline_used + (idx->pool ? idx->pool_used : 0) != used
               || (suffix && GTM_IDENT(r) != r->key + (p->key_len - p->ident_len))
               || strcmp(r->key, p->key) || strcmp(GTM_LOOSE(r), p->loose)
               || strcmp(GTM_IDENT(r), gtm_identity_key(p)))
         {
            printf("[FAIL] pooled matching keys for %s\n", names[i]);
            failures++;
         }
      }
      if (gfx_thumbnail_match_index_finalize_step(idx) || !idx->finalized
            || idx->scratch || idx->parse || idx->names
            || (idx->count && (idx->by_loose != &idx->order.single
                  || idx->order.single != idx->recs)))
      {
         printf("[FAIL] single-step finalize for %s\n", names[i]);
         failures++;
      }
      gfx_thumbnail_match_index_finalize(idx);
      for (j = 0; j < sizeof(labels) / sizeof(*labels); j++)
      {
         const char *queries[2];
         unsigned mode;
         queries[0] = "Unrelated";
         queries[1] = labels[j];
         for (mode = 0; mode < 2; mode++)
         {
            bool expected = gfx_thumbnail_match_find_first(idx, queries, 2,
                  mode != 0, NULL) == GFX_THUMBNAIL_MATCH_FOUND;
            if (gfx_thumbnail_match_single(names[i], queries, 2,
                     mode != 0) != expected)
            {
               printf("[FAIL] single %s against %s mode %u\n",
                     names[i], labels[j], mode);
               failures++;
            }
         }
      }
      gfx_thumbnail_match_index_free(idx);
   }
}

static void test_api(void)
{
   static const char *const names[] = {
      "Tetris (USA).png", "Tetris (USA) (Tengen) (Unl).png", "readme.txt",
      ".png", "Fight, The (Japan).png", "Fight (Japan).png" };
   const char *labels[3];
   const char *refused[2];
   const char *first  = NULL;
   const char *second = NULL;
   gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
   size_t i;
   gfx_thumbnail_match_index_free(NULL);
   gfx_thumbnail_match_index_finalize(NULL);
   if (     gfx_thumbnail_match_index_add(NULL, "a.png")
         || gfx_thumbnail_match_find(NULL, "a", &first)
            != GFX_THUMBNAIL_MATCH_NONE || first)
   {
      printf("[FAIL] NULL index is not refused\n");
      failures++;
   }
   for (i = 0; idx && i < GTM_COUNT(names); i++)
      if (!gfx_thumbnail_match_index_add(idx, names[i]))
      {
         printf("[FAIL] add \"%s\" failed\n", names[i]);
         failures++;
      }
   if (gfx_thumbnail_match_find(idx, "Tetris (USA)", &first)
         != GFX_THUMBNAIL_MATCH_NONE)
   {
      printf("[FAIL] find before finalize\n");
      failures++;
   }
   gfx_thumbnail_match_index_finalize(idx);
   if (gfx_thumbnail_match_index_add(idx, "Late (USA).png"))
   {
      printf("[FAIL] add after finalize is accepted\n");
      failures++;
   }
   labels[0] = NULL;
   labels[1] = "\343\203\206\343\203\210\343\203\252\343\202\271";
   labels[2] = "Tetris (USA)";
   expect(idx, labels, 3, true, GFX_THUMBNAIL_MATCH_FOUND, "Tetris (USA).png");
   expect(idx, labels, 2, true, GFX_THUMBNAIL_MATCH_NONE, NULL);
   expect(idx, labels, 0, true, GFX_THUMBNAIL_MATCH_NONE, NULL);
   labels[1] = "readme";
   expect(idx, labels, 2, true, GFX_THUMBNAIL_MATCH_NONE, NULL);
   refused[0] = "A Fight (Japan)";
   refused[1] = "Fight (Japan)";
   expect(idx, refused, 1, true, GFX_THUMBNAIL_MATCH_REFUSED, NULL);
   expect(idx, refused, 2, true, GFX_THUMBNAIL_MATCH_FOUND,
         "Fight (Japan).png");
   gfx_thumbnail_match_find(idx, "Tetris (USA)", &first);
   gfx_thumbnail_match_find(idx, "Fight (Japan)", &second);
   gfx_thumbnail_match_find(idx, "TETRIS (USA)", &second);
   if (!first || first != second || strcmp(first, "Tetris (USA).png"))
   {
      printf("[FAIL] a found name moved or changed\n");
      failures++;
   }
   gfx_thumbnail_match_index_free(idx);
   idx = gfx_thumbnail_match_index_new();
   gfx_thumbnail_match_index_finalize(idx);
   labels[2] = "Tetris (USA)";
   expect(idx, labels, 3, true, GFX_THUMBNAIL_MATCH_NONE, NULL);
   gfx_thumbnail_match_index_free(idx);
}

static gfx_thumbnail_match_index_t *index_of(const char *const *names,
      size_t count)
{
   gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
   size_t i;
   for (i = 0; idx && i < count; i++)
      gfx_thumbnail_match_index_add(idx, names[i]);
   gfx_thumbnail_match_index_finalize(idx);
   return idx;
}

/* Strict: the entry's region is the first query's that has one, Unknown
 * aside; a query without a region ranks by it. */
static void test_api_regions(void)
{
   static const char *const usa[]  = { "Super Mario World (USA).png" };
   static const char *const both[] = { "Super Mario World (USA).png",
      "Super Mario World (Europe).png" };
   static const char *const game[] = { "Game (USA).png" };
   static const char *const rev[]  = { "Game (USA).png",
      "Game (Europe) (Rev 1).png" };
   static const char *const eu[]   = { "Game (Europe).png" };
   static const char *const de[]   = { "Game (Germany).png",
      "Game (Europe).png" };
   const char *q[3];
   gfx_thumbnail_match_index_t *idx = index_of(usa, GTM_COUNT(usa));
   q[0] = NULL;
   q[1] = "Super Mario World";
   q[2] = "Super Mario World (Europe)";
   expect(idx, q, 3, false, GFX_THUMBNAIL_MATCH_NONE, NULL);
   expect(idx, q, 3, true, GFX_THUMBNAIL_MATCH_FOUND,
         "Super Mario World (USA).png");
   gfx_thumbnail_match_index_free(idx);
   idx = index_of(both, GTM_COUNT(both));
   expect(idx, q, 3, false, GFX_THUMBNAIL_MATCH_FOUND,
         "Super Mario World (Europe).png");
   gfx_thumbnail_match_index_free(idx);
   idx  = index_of(game, GTM_COUNT(game));
   q[0] = "Game (Europe)";
   q[1] = "Game (U)";
   q[2] = "game";
   expect(idx, q, 3, false, GFX_THUMBNAIL_MATCH_NONE, NULL);
   q[0] = NULL;
   expect(idx, q, 3, false, GFX_THUMBNAIL_MATCH_FOUND, "Game (USA).png");
   q[1] = "game";
   expect(idx, q, 3, false, GFX_THUMBNAIL_MATCH_FOUND, "Game (USA).png");
   q[0] = "Game - Other Cut (Europe)";
   q[1] = "Game (E) [!]";
   expect(idx, q, 3, false, GFX_THUMBNAIL_MATCH_NONE, NULL);
   gfx_thumbnail_match_index_free(idx);
   idx = index_of(rev, GTM_COUNT(rev));
   expect(idx, q, 3, false, GFX_THUMBNAIL_MATCH_FOUND,
         "Game (Europe) (Rev 1).png");
   gfx_thumbnail_match_index_free(idx);
   idx  = index_of(eu, GTM_COUNT(eu));
   q[0] = "Game (Unknown)";
   q[1] = "Game (Unknown)";
   q[2] = "Game (USA)";
   expect(idx, q, 3, false, GFX_THUMBNAIL_MATCH_NONE, NULL);
   gfx_thumbnail_match_index_free(idx);
   idx  = index_of(de, GTM_COUNT(de));
   q[0] = NULL;
   q[1] = "Game";
   q[2] = "Game (Germany)";
   expect(idx, q, 3, false, GFX_THUMBNAIL_MATCH_FOUND, "Game (Germany).png");
   q[0] = "Game - Other Cut (Germany)";
   q[1] = "Game (Europe) (Rev 1)";
   expect(idx, q, 2, false, GFX_THUMBNAIL_MATCH_FOUND, "Game (Europe).png");
   gfx_thumbnail_match_index_free(idx);
}

/* f: system, query, expected, tier, then +add and -hide names.
 * strict: the query is kept to its own region. */
static void run_case(const char *dir, char **f, size_t nf, bool strict)
{
   struct names base;
   struct gtm_want want;
   struct gtm_query_slot *p = NULL;
   gfx_thumbnail_match_index_t *idx;
   const struct gtm_rec *hit = NULL;
   enum gfx_thumbnail_match_status st;
   const char *got;
   const char *got_tier;
   unsigned tier = 0;
   bool added    = true;
   size_t i, j;
   memset(&base, 0, sizeof(base));
   for (j = 4; j < nf; j++)
      if ((f[j][0] != '+' && f[j][0] != '-') || !f[j][1])
      {
         printf("[FAIL] %s: bad name field \"%s\"\n", f[1], f[j]);
         failures++;
         return;
      }
   if (strcmp(f[0], "-") && !load_names(dir, f[0], &base))
   {
      printf("[FAIL] %s: cannot read %s/%s.index\n", f[1], dir, f[0]);
      failures++;
      return;
   }
   for (j = 4; j < nf; j++)
   {
      bool used = (f[j][0] == '+');
      for (i = 0; !used && i < base.count; i++)
         used = !strcmp(f[j] + 1, base.v[i]);
      if (!used)
      {
         printf("[FAIL] %s: %s hides no name\n", f[1], f[j]);
         failures++;
      }
   }
   if (!(idx = gfx_thumbnail_match_index_new()))
   {
      printf("[FAIL] %s: index_new failed\n", f[1]);
      failures++;
      names_free(&base);
      return;
   }
   for (i = 0; i < base.count; i++)
   {
      bool hidden = false;
      for (j = 4; j < nf; j++)
         if (f[j][0] == '-' && !strcmp(f[j] + 1, base.v[i]))
            hidden = true;
      if (!hidden && !gfx_thumbnail_match_index_add(idx, base.v[i]))
         added = false;
   }
   for (j = 4; j < nf; j++)
      if (f[j][0] == '+' && !gfx_thumbnail_match_index_add(idx, f[j] + 1))
         added = false;
   if (!added)
   {
      printf("[FAIL] %s: index_add failed\n", f[1]);
      failures++;
      gfx_thumbnail_match_index_free(idx);
      names_free(&base);
      return;
   }
   gfx_thumbnail_match_index_finalize(idx);
   if (strict && !(p = (struct gtm_query_slot*)malloc(sizeof(*p))))
   {
      printf("[FAIL] %s: out of memory\n", f[1]);
      failures++;
      gfx_thumbnail_match_index_free(idx);
      names_free(&base);
      return;
   }
   if (strict)
      gtm_want_of(&want, p, f[1]);
   st       = gtm_find(idx, f[1], strict ? &want : NULL, &hit, &tier, NULL);
   got      = hit ? hit->name : (st == GFX_THUMBNAIL_MATCH_REFUSED) ? "!" : "-";
   got_tier = (st == GFX_THUMBNAIL_MATCH_NONE) ? "-" : tier_names[tier];
   if (strcmp(got, f[2]) || strcmp(got_tier, f[3]))
   {
      printf("[FAIL] %s%s|%s: got %s (%s), want %s (%s)\n",
            strict ? "strict|" : "", f[0], f[1], got, got_tier, f[2], f[3]);
      failures++;
   }
   free(p);
   gfx_thumbnail_match_index_free(idx);
   names_free(&base);
}

static void run_cases(const char *dir, const char *path)
{
   size_t len   = 0;
   unsigned run = 0;
   char *text   = load_file(path, &len);
   char *line;
   char *next;
   if (!text)
   {
      printf("[FAIL] cannot read %s\n", path);
      failures++;
      return;
   }
   for (line = text; line && *line; line = next)
   {
      char *f[64];
      size_t nf = 0;
      size_t k;
      char *p;
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      if ((p = strchr(line, '\r')))
         *p = '\0';
      if (!*line || *line == '#')
         continue;
      f[nf++] = line;
      for (p = line; nf < GTM_COUNT(f) && (p = strchr(p, '|')); )
      {
         *p++    = '\0';
         f[nf++] = p;
      }
      k = strcmp(f[0], "strict") ? 0 : 1;
      if (nf < 4 + k)
      {
         printf("[FAIL] malformed case: %s\n", line);
         failures++;
         continue;
      }
      run_case(dir, f + k, nf - k, k != 0);
      run++;
   }
   printf("%u cases\n", run);
   free(text);
}

/* Digit runs and roman numerals II-XX of a title key, in order: "F1" and
 * "F 1" both read 1; a lone I, V or X is a word, as in T2b. */
static size_t numerals(const char *key, size_t n, unsigned *v, size_t max)
{
   static const char *const romans[] = {
      "i", "ii", "iii", "iv", "v", "vi", "vii", "viii", "ix", "x", "xi",
      "xii", "xiii", "xiv", "xv", "xvi", "xvii", "xviii", "xix", "xx" };
   size_t count = 0;
   size_t i     = 0;
   while (i < n && count < max)
   {
      size_t start = i;
      size_t k;
      while (i < n && key[i] != ' ')
         i++;
      for (k = start; k < i && count < max; )
      {
         size_t d = gtm_span_digits(key + k, i - k);
         if (d)
            v[count++] = gtm_number(key + k, d);
         k += d ? d : 1;
      }
      for (k = 0; k < GTM_COUNT(romans) && count < max; k++)
         if (     i - start > 1 && strlen(romans[k]) == i - start
               && !memcmp(romans[k], key + start, i - start))
            v[count++] = (unsigned)k + 1;
      i++;
   }
   return count;
}

static bool same_numerals(const struct gtm_rec *a, const struct gtm_rec *b)
{
   unsigned va[16], vb[16];
   size_t na = numerals(a->key, a->tlen, va, 16);
   size_t nb = numerals(b->key, b->tlen, vb, 16);
   return na == nb && !memcmp(va, vb, na * sizeof(*va));
}

static void print_pair(const char *label, const struct gtm_rec *a,
      const struct gtm_rec *b)
{
   printf("   %-8s %.*s -> %s\n", label, (int)a->stem_len, a->name, b->name);
}

/* strict: each name is kept to its own region. */
static int measure(const char *dir, int count, char **systems, bool strict)
{
   struct gtm_want want;
   struct gtm_query_slot *p = NULL;
   int s;
   int bad = 0;
   if (strict && !(p = (struct gtm_query_slot*)malloc(sizeof(*p))))
      return 1;
   for (s = 0; s < count; s++)
   {
      struct names l;
      gfx_thumbnail_match_index_t *idx;
      unsigned long hits[5];
      unsigned long none    = 0;
      unsigned long refused = 0;
      unsigned long numeral = 0;
      unsigned t2b_shown    = 0;
      unsigned region_shown = 0;
      size_t i;
      memset(&l, 0, sizeof(l));
      memset(hits, 0, sizeof(hits));
      if (!load_names(dir, systems[s], &l)
            || !(idx = gfx_thumbnail_match_index_new()))
      {
         printf("cannot read %s/%s.index\n", dir, systems[s]);
         names_free(&l);
         bad = 1;
         continue;
      }
      for (i = 0; i < l.count; i++)
         gfx_thumbnail_match_index_add(idx, l.v[i]);
      gfx_thumbnail_match_index_finalize(idx);
      printf("== %s: %u names\n", systems[s], (unsigned)idx->count);
      for (i = 0; i < idx->count; i++)
      {
         const struct gtm_rec *r   = &idx->recs[i];
         const struct gtm_rec *hit = NULL;
         char stem[GTM_NAME_MAX];
         unsigned tier = 0;
         enum gfx_thumbnail_match_status st;
         memcpy(stem, r->name, r->stem_len);
         stem[r->stem_len] = '\0';
         if (strict)
            gtm_want_of(&want, p, stem);
         st = gtm_find(idx, stem, strict ? &want : NULL, &hit, &tier, r);
         if (st == GFX_THUMBNAIL_MATCH_NONE)
            none++;
         else if (st == GFX_THUMBNAIL_MATCH_REFUSED)
            refused++;
         else
         {
            hits[tier]++;
            if (!same_numerals(r, hit))
            {
               print_pair("NUMERAL", r, hit);
               numeral++;
            }
            else if (tier == GTM_T2B && t2b_shown < 20)
            {
               print_pair("t2b", r, hit);
               t2b_shown++;
            }
            else if (   (tier == GTM_T3 || tier == GTM_T3B)
                     && hit->region != r->region && region_shown < 20)
            {
               print_pair("region", r, hit);
               region_shown++;
            }
         }
      }
      printf("   t0 %lu  t2 %lu  t2b %lu  t3 %lu  t3b %lu  none %lu  "
            "refused %lu  numeral failures %lu\n", hits[GTM_T0], hits[GTM_T2],
            hits[GTM_T2B], hits[GTM_T3], hits[GTM_T3B], none, refused, numeral);
      if (numeral)
         bad = 1;
      gfx_thumbnail_match_index_free(idx);
      names_free(&l);
   }
   free(p);
   return bad;
}

struct sort_el
{
   unsigned key;
   unsigned seq;
};

static int sort_el_cmp_key(const void *pa, const void *pb)
{
   const struct sort_el *a = (const struct sort_el*)pa;
   const struct sort_el *b = (const struct sort_el*)pb;
   return (a->key > b->key) - (a->key < b->key);
}

static int sort_el_cmp_stable(const void *pa, const void *pb)
{
   const struct sort_el *a = (const struct sort_el*)pa;
   const struct sort_el *b = (const struct sort_el*)pb;
   int r                   = sort_el_cmp_key(pa, pb);
   return r ? r : (a->seq > b->seq) - (a->seq < b->seq);
}

/* Moves of the step just taken; a new _begin resets the count. */
static size_t step_moves(const gfx_thumbnail_match_sort_t *s,
      const char *base, size_t moved)
{
   return (s->base == base) ? s->moved - moved : s->moved;
}

/* Stable on equal keys, bounded per step, any length. */
static size_t ordered_comparisons;

static int ordered_cmp(const void *a, const void *b)
{
   ordered_comparisons++;
   return sort_el_cmp_key(a, b);
}

static void test_sort(void)
{
   static const size_t lens[] = { 0, 1, 2, 3, 7,
      GFX_THUMBNAIL_MATCH_SORT_STEP - 1, GFX_THUMBNAIL_MATCH_SORT_STEP,
      GFX_THUMBNAIL_MATCH_SORT_STEP + 1, 2 * GFX_THUMBNAIL_MATCH_SORT_STEP + 3,
      5 * GFX_THUMBNAIL_MATCH_SORT_STEP + 1 };
   size_t n;
   {
      static struct sort_el a[GFX_THUMBNAIL_MATCH_SORT_STEP + 5];
      static struct sort_el tmp[GTM_COUNT(a)];
      gfx_thumbnail_match_sort_t s;
      size_t i;
      for (i = 0; i < GTM_COUNT(a); i++)
      {
         a[i].key = (unsigned)i / 3;
         a[i].seq = (unsigned)i;
      }
      ordered_comparisons = 0;
      gfx_thumbnail_match_sort_begin(&s, a, tmp, GTM_COUNT(a), sizeof(*a),
            ordered_cmp);
      if (!gfx_thumbnail_match_sort_step(&s)
            || ordered_comparisons != GFX_THUMBNAIL_MATCH_SORT_STEP)
      {
         printf("[FAIL] ordered scan exceeded its step budget\n");
         failures++;
      }
      while (gfx_thumbnail_match_sort_step(&s)) {}
      for (i = 0; i < GTM_COUNT(a) && a[i].seq == i; i++) {}
      if (i != GTM_COUNT(a) || ordered_comparisons != GTM_COUNT(a) - 1 || s.moved)
      {
         printf("[FAIL] ordered runs lost stability or merged individually\n");
         failures++;
      }
      a[GTM_COUNT(a) - 1].key = 0;
      gfx_thumbnail_match_sort_begin(&s, a, NULL, GTM_COUNT(a), sizeof(*a),
            ordered_cmp);
      while (!s.width && gfx_thumbnail_match_sort_step(&s)) {}
      if (s.width == 1)
      {
         printf("[FAIL] final entry requested merge storage\n");
         failures++;
         s.dst = (char*)tmp;
      }
      for (;;)
      {
         size_t before = s.moved;
         if (!gfx_thumbnail_match_sort_step(&s))
            break;
         if (s.moved - before > GFX_THUMBNAIL_MATCH_SORT_STEP)
         {
            printf("[FAIL] final entry exceeded its step budget\n");
            failures++;
            break;
         }
      }
      if (a[3].seq != GTM_COUNT(a) - 1 || s.moved > GTM_COUNT(a))
      {
         printf("[FAIL] final entry did not move stably in place\n");
         failures++;
      }

      /* Thirteen passes, including a pair pass spanning two steps. */
      for (i = 0; i < GTM_COUNT(a); i++)
         a[i].key = (unsigned)(GTM_COUNT(a) - i);
      gfx_thumbnail_match_sort_begin(&s, a, tmp, GTM_COUNT(a), sizeof(*a),
            ordered_cmp);
      while (gfx_thumbnail_match_sort_step(&s)) {}
      for (i = 0; i < GTM_COUNT(a) && a[i].key == i + 1; i++) {}
      if (i != GTM_COUNT(a) || s.moved > 13 * GTM_COUNT(a))
      {
         printf("[FAIL] odd merge pass count required a copy back\n");
         failures++;
      }

      /* Two ordered halves in reverse order. */
      for (i = 0; i < 64; i++)
         a[i].key = (unsigned)i ^ 32;
      ordered_comparisons = 0;
      gfx_thumbnail_match_sort_begin(&s, a, tmp, 64, sizeof(*a), ordered_cmp);
      while (gfx_thumbnail_match_sort_step(&s)) {}
      for (i = 0; i < 64 && a[i].key == i; i++) {}
      if (i != 64 || ordered_comparisons >= 6 * 32)
      {
         printf("[FAIL] disjoint runs did not merge in blocks\n");
         failures++;
      }
   }
   for (n = 0; n < GTM_COUNT(lens); n++)
   {
      gfx_thumbnail_match_sort_t s;
      size_t len           = lens[n];
      size_t most          = 0;
      unsigned long v      = 12345;
      struct sort_el *a    = (struct sort_el*)malloc((len + 1) * sizeof(*a));
      struct sort_el *ref  = (struct sort_el*)malloc((len + 1) * sizeof(*a));
      struct sort_el *tmp  = (struct sort_el*)malloc((len + 1) * sizeof(*a));
      size_t i;
      if (!a || !ref || !tmp)
      {
         printf("[FAIL] sort %u: OOM\n", (unsigned)len);
         failures++;
         free(a);
         free(ref);
         free(tmp);
         continue;
      }
      for (i = 0; i < len; i++)
      {
         v        = (v * 1103515245UL + 12345UL) & 0x7fffffffUL;
         a[i].key = (unsigned)(v % (len / 3 + 1));
         a[i].seq = (unsigned)i;
      }
      memcpy(ref, a, len * sizeof(*a));
      qsort(ref, len, sizeof(*ref), sort_el_cmp_stable);
      gfx_thumbnail_match_sort_begin(&s, a, tmp, len, sizeof(*a),
            sort_el_cmp_key);
      for (;;)
      {
         size_t moved = s.moved;
         bool more    = gfx_thumbnail_match_sort_step(&s);
         size_t m     = s.moved - moved;
         if (m > most)
            most = m;
         if (!more)
         {
            if (m)
            {
               printf("[FAIL] sort %u: the last step moved %u\n",
                     (unsigned)len, (unsigned)m);
               failures++;
            }
            break;
         }
      }
      if (most > GFX_THUMBNAIL_MATCH_SORT_STEP)
      {
         printf("[FAIL] sort %u: a step moved %u\n", (unsigned)len,
               (unsigned)most);
         failures++;
      }
      if (len && memcmp(a, ref, len * sizeof(*a)))
      {
         printf("[FAIL] sort %u: not qsort's stable order\n", (unsigned)len);
         failures++;
      }
      if (gfx_thumbnail_match_sort_step(&s))
      {
         printf("[FAIL] sort %u: a step after the end\n", (unsigned)len);
         failures++;
      }
      free(a);
      free(ref);
      free(tmp);
   }
}

/* Runs the stepped finalize on idx, unfinalized, and compares both orders
 * with qsort's. Returns false on a failure. */
static bool check_steps(gfx_thumbnail_match_index_t *idx, const char *what,
      bool timed)
{
   struct gtm_rec *ref;
   const struct gtm_rec **ref_loose;
   char stem[GTM_NAME_MAX];
   const char *found = NULL;
   size_t count      = idx->count;
   size_t steps      = 0;
   size_t most       = 0;
   size_t dups       = 0;
   clock_t slow      = 0;
   clock_t all       = 0;
   bool ok           = true;
   size_t i;
   if (!(ref = (struct gtm_rec*)malloc((count + 1) * sizeof(*ref))))
      return false;
   memcpy(ref, idx->recs, count * sizeof(*ref));
   qsort(ref, count, sizeof(*ref), gtm_cmp_title);
   for (i = 1; i < count; i++)
      if (!strcmp(ref[i - 1].name, ref[i].name))
         dups++;
   stem[0] = '\0';
   if (count)
   {
      memcpy(stem, ref[0].name, ref[0].stem_len);
      stem[ref[0].stem_len] = '\0';
   }
   for (;;)
   {
      const char *base = idx->sorting ? idx->work.sort.base : NULL;
      size_t moved     = idx->sorting ? idx->work.sort.moved : 0;
      clock_t t0       = clock();
      bool more        = gfx_thumbnail_match_index_finalize_step(idx);
      clock_t t        = clock() - t0;
      size_t m         = count > 1 ? step_moves(&idx->work.sort, base, moved) : 0;
      all             += t;
      if (t > slow)
         slow = t;
      if (m > most)
         most = m;
      if (!more)
         break;
      steps++;
      if (steps == 1 && count)
      {
         const char *out = NULL;
         if (     gfx_thumbnail_match_index_add(idx, "Late (USA).png")
               || gfx_thumbnail_match_find(idx, stem, &out)
                  != GFX_THUMBNAIL_MATCH_NONE || out)
         {
            printf("[FAIL] %s: add or find during finalize\n", what);
            ok = false;
         }
      }
   }
   if (most > GFX_THUMBNAIL_MATCH_SORT_STEP)
   {
      printf("[FAIL] %s: a step moved %u\n", what, (unsigned)most);
      ok = false;
   }
   if (count && gfx_thumbnail_match_find(idx, stem, &found)
         != GFX_THUMBNAIL_MATCH_FOUND)
   {
      printf("[FAIL] %s: no find once finalized\n", what);
      ok = false;
   }
   if (!idx->finalized || idx->scratch || idx->count != count)
   {
      printf("[FAIL] %s: not finalized\n", what);
      ok = false;
   }
   else if (count && memcmp(idx->recs, ref, count * sizeof(*ref)))
   {
      printf("[FAIL] %s: title order differs from qsort\n", what);
      ok = false;
   }
   else if (count && (ref_loose = (const struct gtm_rec**)malloc(
         count * sizeof(*ref_loose))))
   {
      for (i = 0; i < count; i++)
         ref_loose[i] = &idx->recs[i];
      qsort(ref_loose, count, sizeof(*ref_loose), gtm_cmp_loose);
      for (i = 0; i < count; i++)
         if ((idx->by_loose ? idx->by_loose[i] : &idx->recs[i]) != ref_loose[i])
            break;
      if (i != count)
      {
         printf("[FAIL] %s: loose order differs from qsort\n", what);
         ok = false;
      }
      free(ref_loose);
   }
   if (timed)
      printf("== %s: %u names, %u duplicate names, %u steps, at most %u "
            "moves and %.3f ms a step, %.1f ms in all: %s\n", what,
            (unsigned)count, (unsigned)dups, (unsigned)steps + 1,
            (unsigned)most, slow * 1000.0 / CLOCKS_PER_SEC,
            all * 1000.0 / CLOCKS_PER_SEC, ok ? "same as qsort" : "FAILED");
   free(ref);
   return ok;
}

/* Many names per title, in no order: every tie-break is reached. */
static void test_finalize_steps(void)
{
   static const char *const titles[] = { "Tetris", "TETRIS", "Tetris 2",
      "Fight, The", "The Fight", "Fight", "Game & Watch", "Game and Watch",
      "Super Game", "Super Game II", "Super Game 2", "Pac-Man", "Pac Man",
      "Ys", "Ys I & II", "Zelda" };
   static const char *const regions[] = { "USA", "Europe", "Japan", "World",
      "USA, Europe", "Japan, USA", "Germany", "France" };
   gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
   size_t n                         = 2 * GFX_THUMBNAIL_MATCH_SORT_STEP + 1001;
   size_t i;
   for (i = 0; idx && i < n; i++)
   {
      char name[64];
      unsigned v = (unsigned)((i * 7919) % 16384);
      sprintf(name, "%s (%s) (Rev %u).%s", titles[v % 16],
            regions[(v / 16) % 8], v / 128, (v % 5) ? "png" : "jpg");
      if (!gfx_thumbnail_match_index_add(idx, name))
         break;
   }
   if (!idx || idx->count != n || !check_steps(idx, "stepped finalize", false))
   {
      printf("[FAIL] stepped finalize\n");
      failures++;
   }
   gfx_thumbnail_match_index_free(idx);
}

static int steps_lists(const char *dir, int count, char **systems)
{
   int s;
   int bad = 0;
   for (s = 0; s < count; s++)
   {
      struct names l;
      gfx_thumbnail_match_index_t *idx = NULL;
      size_t i;
      memset(&l, 0, sizeof(l));
      if (     !load_names(dir, systems[s], &l)
            || !(idx = gfx_thumbnail_match_index_new()))
      {
         printf("cannot read %s/%s.index\n", dir, systems[s]);
         bad = 1;
      }
      for (i = 0; idx && i < l.count; i++)
         gfx_thumbnail_match_index_add(idx, l.v[i]);
      if (idx && !check_steps(idx, systems[s], true))
         bad = 1;
      gfx_thumbnail_match_index_free(idx);
      names_free(&l);
   }
   return bad;
}

/* Report CPU time separately from the correctness suite. Use the same
 * candidates for direct and fallback hits so the extra label is the
 * only difference between the two runs. */
static int measure_exact(void)
{
   static const char *names[] = {
      "Super Mario World (USA).png", "Rock_n_Roll Racing (Europe).png",
      "Street Fighter II - The World Warrior (Japan).jpg",
      "Sonic The Hedgehog (USA, Europe).png"
   };
   static const char *queries[][2] = {
      { "Other", "Super Mario World (USA)" },
      { "Other", "Rock&n:Roll Racing (Europe)" },
      { "Other", "Street Fighter II - The World Warrior (Japan)" },
      { "Other", "Sonic The Hedgehog (USA, Europe)" }
   };
   unsigned count, trial;
   for (count = 1; count <= 2; count++)
      for (trial = 0; trial < 5; trial++)
      {
         unsigned i, hits = 0;
         clock_t start = clock();
         for (i = 0; i < 1000000; i++)
         {
            size_t k = i % GTM_COUNT(names);
            hits += gfx_thumbnail_match_single(names[k],
                  queries[k] + (2 - count), count, false);
         }
         printf("%s: %u hits in %.2f ms\n", count == 1 ? "direct" : "fallback",
               hits, (clock() - start) * 1000.0 / CLOCKS_PER_SEC);
         if (hits != 1000000)
            return 1;
      }
   return 0;
}

int main(int argc, char **argv)
{
   if (argc == 2 && !strcmp(argv[1], "--measure-exact"))
      return measure_exact();
   if (argc >= 4 && !strcmp(argv[1], "--measure"))
      return measure(argv[2], argc - 3, argv + 3, false);
   if (argc >= 4 && !strcmp(argv[1], "--measure-strict"))
      return measure(argv[2], argc - 3, argv + 3, true);
   if (argc >= 4 && !strcmp(argv[1], "--steps"))
      return steps_lists(argv[2], argc - 3, argv + 3);
   if (argc != 3)
   {
      printf("usage: %s FIXTURES CASES\n"
             "       %s --measure NAMES SYSTEM...\n"
             "       %s --measure-strict NAMES SYSTEM...\n"
             "       %s --measure-exact\n"
             "       %s --steps NAMES SYSTEM...\n",
             argv[0], argv[0], argv[0], argv[0], argv[0]);
      return 2;
   }
   test_parser();
   test_fold();
   test_query_lengths();
   test_api();
   test_single();
   test_shared_stems();
   test_stem_hash();
   test_pool_boundary();
   test_shared_order();
   test_name_growth();
   test_api_regions();
   test_sort();
   test_finalize_steps();
   run_cases(argv[1], argv[2]);
   if (failures)
   {
      printf("%d failure(s)\n", failures);
      return 1;
   }
   printf("[pass] gfx_thumbnail_match_test\n");
   return 0;
}
