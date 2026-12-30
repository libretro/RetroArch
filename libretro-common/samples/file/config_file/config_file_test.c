/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (config_file_test.c).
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

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
#include <limits.h>
#include <ctype.h>
#include <errno.h>

#include <array/rhmap.h>
#include <file/config_file.h>
#include <file/config_file_userdata.h>
#include <file/file_path.h>

static void test_config_file_parse_contains(
      const char *cfgtext,
      const char *key, const char *val)
{
   char *cfgtext_copy = strdup(cfgtext);
   config_file_t *cfg = config_file_new_from_string(cfgtext_copy, NULL);
   char          *out = NULL;
   bool            ok = false;

   free(cfgtext_copy);

   if (!cfg)
      abort();

   ok = config_get_string(cfg, key, &out);
   if (ok != (bool)val)
      abort();
   if (!val)
   {
      /* The harness frees everything it allocates so that under
       * strict LeakSanitizer any surviving allocation belongs to
       * config_file itself - this early return previously leaked
       * the conf (and masked real parser leaks behind harness
       * noise). */
      config_file_free(cfg);
      return;
   }

   if (!out)
      out = strdup("");
   if (strcmp(out, val) != 0)
   {
      printf("[FAILED] Key [%s] Doesn't contain val [%s]\n", key, val);
      abort();
   }
   printf("[SUCCESS] Key [%s] contains val [%s]\n", key, val);
   free(out);
   config_file_free(cfg);
}

/* Regression for commit 87f2d0b (memcmp OOB on short '#' comment lines).
 *
 * The bug was in config_file_parse_line() reading 8 or 10 bytes past
 * the end of a shrunken line buffer produced by filestream_getline().
 * Triggering it requires going through the file path, not the
 * from-string path: config_file_new_from_string() keeps the entire
 * string live, while filestream_getline() realloc-shrinks each line
 * to exactly strlen+1 bytes for any line shorter than ~192 chars.
 *
 * Under AddressSanitizer the unpatched code aborts with a
 * heap-buffer-overflow READ on any short '#' line.  On non-ASan
 * builds the comparison's result depends on stale heap bytes
 * adjacent to the allocation -- a real attacker-observable
 * non-determinism, not a cosmetic issue.
 */
static void test_config_file_short_comments(void)
{
   const char *content =
      "#\n"
      "#h\n"
      "#hi\n"
      "#inc\n"
      "#includ\n"
      "#includez\n"
      "#referenc\n"
      "#referencez\n"
      "foo = \"bar\"\n";
   const char *tmp_path = "rarch_cfg_short_comment_test.cfg";
   FILE          *fp    = fopen(tmp_path, "wb");
   config_file_t *cfg;
   char          *out   = NULL;

   if (!fp)
      abort();
   fputs(content, fp);
   fclose(fp);

   cfg = config_file_new(tmp_path);
   remove(tmp_path);
   if (!cfg)
      abort();

   if (!config_get_string(cfg, "foo", &out) || !out || strcmp(out, "bar") != 0)
   {
      printf("[FAILED] short-comment regression: foo!=bar (got %s)\n",
            out ? out : "(null)");
      abort();
   }
   printf("[SUCCESS] short '#' comment lines parsed without OOB\n");
   free(out);
   config_file_free(cfg);
}

/* Regression for commit <round2-TBD> (config_get_int family silent zero).
 *
 * config_get_int, config_get_uint, config_get_uint64 and
 * config_get_hex used to return true with *in = 0 when handed a
 * string that has no leading digits at all.  A typo in a config
 * file (width = abc) would silently become width = 0 with no
 * indication of failure.  The patch adds the same end-pointer and
 * no-digits-consumed checks that config_get_size_t already used.
 *
 * These test cases all must return false on patched code.  On
 * unpatched code they return true with *in = 0.
 */
static void test_config_get_int_rejects(const char *raw_val)
{
   char cfgtext[256];
   char *copy;
   config_file_t *cfg;
   int              out_int   = 0x5a5a5a;
   unsigned         out_uint  = 0x5a5a5a;
   uint64_t         out_u64   = 0x5a5a5a;

   /* Quote the value so the parser preserves trailing text and
    * whitespace; without quotes the parser stops at the first space
    * and "42 extra" would be stored as just "42". */
   snprintf(cfgtext, sizeof(cfgtext),
         "ival = \"%s\"\nuval = \"%s\"\nu64 = \"%s\"\n",
         raw_val, raw_val, raw_val);

   copy = strdup(cfgtext);
   cfg  = config_file_new_from_string(copy, NULL);
   free(copy);
   if (!cfg)
      abort();

   if (config_get_int(cfg, "ival", &out_int))
   {
      printf("[FAILED] config_get_int accepted \"%s\" -> %d\n", raw_val, out_int);
      abort();
   }
   if (out_int != 0x5a5a5a)
   {
      printf("[FAILED] config_get_int wrote *in on reject for \"%s\": got %d\n",
            raw_val, out_int);
      abort();
   }
   if (config_get_uint(cfg, "uval", &out_uint))
   {
      printf("[FAILED] config_get_uint accepted \"%s\" -> %u\n", raw_val, out_uint);
      abort();
   }
   if (config_get_uint64(cfg, "u64", &out_u64))
   {
      printf("[FAILED] config_get_uint64 accepted \"%s\" -> %llu\n",
            raw_val, (unsigned long long)out_u64);
      abort();
   }
   printf("[SUCCESS] rejected non-numeric value \"%s\"\n", raw_val);
   config_file_free(cfg);
}

/* config_get_hex accepts base-16 digits ([0-9a-fA-F]) which includes
 * strings like "abc" and "face" -- those are valid hex.  Test with
 * characters that are not valid in any base. */
static void test_config_get_hex_rejects(const char *raw_val)
{
   char cfgtext[256];
   char *copy;
   config_file_t *cfg;
   unsigned out_hex = 0x5a5a5a;

   snprintf(cfgtext, sizeof(cfgtext), "hval = \"%s\"\n", raw_val);
   copy = strdup(cfgtext);
   cfg  = config_file_new_from_string(copy, NULL);
   free(copy);
   if (!cfg)
      abort();

   if (config_get_hex(cfg, "hval", &out_hex))
   {
      printf("[FAILED] config_get_hex accepted \"%s\" -> 0x%x\n",
            raw_val, out_hex);
      abort();
   }
   if (out_hex != 0x5a5a5a)
   {
      printf("[FAILED] config_get_hex wrote *in on reject for \"%s\"\n", raw_val);
      abort();
   }
   printf("[SUCCESS] config_get_hex rejected non-hex \"%s\"\n", raw_val);
   config_file_free(cfg);
}

static void test_config_get_int_accepts(const char *raw_val, int want_int)
{
   char cfgtext[256];
   char *copy;
   config_file_t *cfg;
   int out_int = 0;

   snprintf(cfgtext, sizeof(cfgtext), "ival = \"%s\"\n", raw_val);
   copy = strdup(cfgtext);
   cfg  = config_file_new_from_string(copy, NULL);
   free(copy);
   if (!cfg)
      abort();

   if (!config_get_int(cfg, "ival", &out_int) || out_int != want_int)
   {
      printf("[FAILED] config_get_int(\"%s\") expected %d got %d\n",
            raw_val, want_int, out_int);
      abort();
   }
   printf("[SUCCESS] config_get_int(\"%s\") == %d\n", raw_val, want_int);
   config_file_free(cfg);
}

/* Regression for commit <round4-TBD> (config_file_deinitialize
 * leaves dangling pointers).
 *
 * config_file_deinitialize() is a public API.  Pre-patch it freed
 * entries, includes, references, path and the hash map but left the
 * struct\'s pointer fields pointing at the just-freed memory.  Any
 * subsequent call on that struct -- whether accidental double-
 * deinit, reuse, or another access via the public API -- chased
 * dangling pointers.  Post-patch all fields are NULLed.
 *
 * This test loads a config, deinitializes it without freeing the
 * struct, then verifies that the struct\'s internal pointers are
 * all NULL.  On unpatched code several of these would be stale
 * non-NULL pointers to freed memory.
 *
 * Note: this inspects the config_file_t fields directly (white-box
 * test).  The public header exposes the struct definition so this
 * is legal, though a little unusual; there is no public getter for
 * "is this struct still live".  The alternative -- provoking a
 * real UAF via a second API call -- would fire ASan on unpatched
 * but also crash on patched for unrelated reasons (add_reference
 * dereferences conf->path unconditionally).  This direct field
 * inspection is the cleanest way to assert the patch\'s invariant.
 */
static void test_config_file_deinitialize_clears_fields(void)
{
   config_file_t *cfg;
   const char    *tmp_path = "rarch_cfg_deinit_test.cfg";
   FILE          *fp       = fopen(tmp_path, "wb");

   if (!fp)
      abort();
   fputs("foo = \"bar\"\nbaz = \"qux\"\n", fp);
   fclose(fp);

   cfg = config_file_new(tmp_path);
   remove(tmp_path);
   if (!cfg)
      abort();

   /* Add a reference so conf->references is non-NULL before deinit. */
   config_file_add_reference(cfg, "some_ref");

   /* Deinitialize without freeing the struct. */
   config_file_deinitialize(cfg);

   /* Every pointer field must now be NULL.  Pre-patch these would
    * be stale pointers to freed memory. */
   if (cfg->entries != NULL)
   {
      printf("[FAILED] deinit left entries as dangling %p\n", (void*)cfg->entries);
      free(cfg);
      abort();
   }
   if (cfg->includes != NULL)
   {
      printf("[FAILED] deinit left includes as dangling %p\n", (void*)cfg->includes);
      free(cfg);
      abort();
   }
   if (cfg->references != NULL)
   {
      printf("[FAILED] deinit left references as dangling %p\n", (void*)cfg->references);
      free(cfg);
      abort();
   }
   if (cfg->path != NULL)
   {
      printf("[FAILED] deinit left path as dangling %p\n", (void*)cfg->path);
      free(cfg);
      abort();
   }
   /* entries_map is cleared by RHMAP_FREE on all versions so we do
    * not check it here. */

   printf("[SUCCESS] config_file_deinitialize cleared all dangling pointer fields\n");
   free(cfg);
}

/* Smoke test for commit <round4-TBD> (isgraph((int)char) UB on
 * signed-char platforms).
 *
 * In the config parser, isgraph() is called on each byte of the
 * key / unquoted value to find the token end.  Pre-patch the cast
 * was (int), so bytes >= 0x80 became negative ints on signed-char
 * platforms.  The C standard says ctype functions must be called
 * with EOF or an unsigned-char value; anything else is undefined
 * behaviour.  glibc and musl happen to handle negative arguments
 * gracefully, but stricter libcs (Solaris, some embedded toolchains)
 * trip an assert or array-bounds fault.  Post-patch the cast is
 * (unsigned char).
 *
 * This is explicitly a smoke test: glibc and musl do not fire on
 * the pre-patch code either, so this test passes on both patched
 * and unpatched sources when run on a typical Linux host.  Its
 * value is two-fold:
 *   - Under UBSan with ctype function-arg instrumentation, the
 *     pre-patch code would trip (currently not wired into this
 *     test suite).
 *   - On a stricter libc, the pre-patch code would crash; this
 *     test therefore documents the expected contract and catches
 *     any future regression on such a platform.
 *
 * The test feeds a config value containing bytes in the 0x80-0xFF
 * range and verifies the parser does not crash.  Per the isgraph
 * contract these bytes are non-graph in the C locale, so the parser
 * will reject the key -- which is the CORRECT behaviour.  The test
 * passes if the parser completes cleanly rather than crashing.
 */
static void test_config_file_high_bit_bytes_smoke(void)
{
   /* Config with a high-bit byte (0xC3 0xA9 is UTF-8 "e-acute") in
    * both the key and the value.  The parser\'s isgraph() check
    * terminates the key at the first non-graph byte, so this line
    * is rejected as a syntactic error -- that is fine; what we care
    * about is that the ctype call did not trip UB on the 0xC3 byte. */
   const char    *cfgtext  = "caf\xc3\xa9 = \"valu\xc3\xa9\"\n"
                             "plain = \"ok\"\n";
   char          *copy     = strdup(cfgtext);
   config_file_t *cfg      = config_file_new_from_string(copy, NULL);
   char          *out      = NULL;
   free(copy);

   if (!cfg)
   {
      printf("[FAILED] parser refused to load config containing high-bit bytes\n");
      abort();
   }

   /* Sanity: the plain key on the following line should still parse.
    * This confirms the parser recovered from the rejected key and
    * kept going rather than bailing on the whole file. */
   if (!config_get_string(cfg, "plain", &out) || !out || strcmp(out, "ok") != 0)
   {
      printf("[FAILED] high-bit byte line disrupted subsequent parsing: plain=%s\n",
            out ? out : "(null)");
      free(out);
      config_file_free(cfg);
      abort();
   }

   free(out);
   config_file_free(cfg);
   printf("[SUCCESS] high-bit byte in config parsed without crash\n");
}

/* A wrapped cluster can contain an entry at home between the hole
 * and an entry that must move. Exercise both key ownership modes. */
static void test_config_map_removal(void)
{
   int borrow;
   for (borrow = 0; borrow <= 1; borrow++)
   {
      static const char *const names[] = {"first", "home", "third", "fourth"};
      int *map = NULL;
      int i;
      uint32_t last;
      if (borrow)
         RHMAP_BORROW_KEYS(map);
      RHMAP_FIT(map, 4);
      last = (uint32_t)RHMAP_MAX(map);
      for (i = 0; i < 4; i++)
         RHMAP_SET_FULL(map, last + (i == 1), names[i], (i + 1) * 11);
      RHMAP_DEL_IDX(map, last);
      if (RHMAP_LEN(map) != 3 || RHMAP_HAS_FULL(map, last, "first")
            || RHMAP_IDX_FULL(map, last + 1, "home") != 0
            || RHMAP_IDX_FULL(map, last, "third") != last || map[last] != 33
            || RHMAP_IDX_FULL(map, last, "fourth") != 1 || map[1] != 44)
         abort();
      if (!RHMAP_DEL_FULL(map, last, "third")
            || RHMAP_DEL_FULL(map, last, "third")
            || RHMAP_LEN(map) != 2
            || map[0] != 22
            || RHMAP_IDX_FULL(map, last, "fourth") != last || map[last] != 44)
         abort();
      RHMAP_FREE(map);
   }
}

static void test_config_duplicate_at_capacity(void)
{
   char text[] = "a = first\nb = 2\nc = 3\nd = 4\ne = 5\nf = 6\ng = 7\nh = 8\n"
      "a = duplicate\n";
   config_file_t *cfg = config_file_new_from_string(text, NULL);
   struct config_entry_list *entry;
   /* The initial 16 slots hold eight keys without growing. */
   if (!cfg || cfg->entries_map->capacity != 16
         || cfg->entries_map->count != 8
         || !(entry = config_get_entry(cfg, "a"))
         || strcmp(entry->value, "first")
         || !cfg->tail || strcmp(cfg->tail->value, "duplicate"))
      abort();
   config_file_free(cfg);
}

/* These keys have the same internal hash on little-endian hosts.
 * Exercise the read probe across growth and deletion of the first
 * key, which can move the second key into its slot. */
static void test_config_lookup_collision(void)
{
   static const char first[] = "option_77876";
   static const char second[] = "option_152064";
   char text[] = "option_77876 = first\noption_152064 = second\n"
      "option_77876 = duplicate\n";
   config_file_t *cfg = config_file_new_from_string(text, NULL);
   struct config_entry_list *entry;
   if (!cfg || cfg->entries_map->count != 2
         || !(entry = config_get_entry(cfg, first))
         || strcmp(entry->value, "first")
         || !(entry = config_get_entry(cfg, second))
         || strcmp(entry->value, "second")
         || !entry->next || strcmp(entry->next->value, "duplicate"))
      abort();
   config_file_free(cfg);

   cfg = config_file_new_alloc();
   if (!cfg || config_get_entry(cfg, first)
         || config_get_entry_len(cfg, second, sizeof(second) - 1))
      abort();
   config_unset(cfg, first);
   if (cfg->flags & CONF_FILE_FLG_MODIFIED)
      abort();
   config_set_string(cfg, first, "first");
   if (config_get_entry(cfg, second))
      abort();
   config_set_string(cfg, second, "second");
   config_file_reserve(cfg, 1024);
   config_set_string(cfg, second, "changed");
   entry = config_get_entry_len(cfg, second, sizeof(second) - 1);
   if (!entry || strcmp(entry->value, "changed")
         || !config_get_entry(cfg, first)
         || strcmp(config_get_entry(cfg, first)->value, "first"))
      abort();
   config_unset(cfg, first);
   if (config_get_entry(cfg, first) || config_get_entry(cfg, second) != entry)
      abort();
   config_unset(cfg, second);
   if (config_get_entry(cfg, second))
      abort();
   /* The map is empty but the list still has its old tail. */
   cfg->flags &= ~CONF_FILE_FLG_MODIFIED;
   config_unset(cfg, second);
   if ((cfg->flags & CONF_FILE_FLG_MODIFIED) || cfg->tail != entry)
      abort();
   config_set_string(cfg, first, "again");
   if (!entry->next || entry->next != cfg->tail
         || config_get_entry(cfg, first) != cfg->tail
         || strcmp(cfg->tail->value, "again"))
      abort();
   config_file_free(cfg);
}

static void test_config_file_hash_map_agreement(void)
{
   /* Every parsed key must resolve through the same internal hash
    * used for lookups, across all key lengths and ASCII bytes. */
   char *cfgtext = (char*)malloc(8192);
   const size_t capacity = 8192;
   size_t _len   = 0;
   int i;
   int checked   = 0;
   int misses    = 0;
   config_file_t *cfg           = NULL;
   struct config_file_entry ent;

   if (!cfgtext)
      abort();

   /* One key per accepted byte: k<byte>x = "v" */
   for (i = 0x21; i <= 0x7e; i++)
   {
      if (i == '=' || i == '#' || i == '"')
         continue; /* structural characters cannot appear bare */
      _len += snprintf(cfgtext + _len, capacity - _len,
            "k%cx = \"v%d\"\n", (char)i, i);
   }
   /* Plus long keys and a duplicate */
   _len += snprintf(cfgtext + _len, capacity - _len,
         "%s = \"long\"\n", "a_rather_long_configuration_key_name_to_cross_hash_word_sizes");
   _len += snprintf(cfgtext + _len, capacity - _len,
         "dup = \"first\"\ndup = \"second\"\n");

   cfg = config_file_new_from_string(cfgtext, NULL);
   free(cfgtext);

   if (!cfg)
   {
      printf("[FAILED] hash-map agreement: parse failed\n");
      abort();
   }

   if (config_get_entry_list_head(cfg, &ent))
   {
      do
      {
         if (ent.key)
         {
            const struct config_entry_list *hit =
                  config_get_entry(cfg, ent.key);
            checked++;
            if (!hit || config_get_entry_len(cfg, ent.key, strlen(ent.key)) != hit)
               misses++;
            /* The map keeps the *first* entry for a duplicated
             * key; for unique keys the value must match. */
            else if (strcmp(ent.key, "dup") && strcmp(hit->value, ent.value))
               misses++;
         }
      } while (config_get_entry_list_next(&ent));
   }

   if (misses == 0 && checked > 80)
      printf("[SUCCESS] all %d parsed keys resolve through the hash map\n",
            checked);
   else
   {
      printf("[FAILED] hash-map agreement: %d misses of %d keys\n",
            misses, checked);
      abort();
   }

   config_file_free(cfg);
}

static void test_config_file_stream_matches_from_string(void)
{
   /* Push the same text through the streaming parser in packet
    * sizes that cross every line boundary (1 and 7 bytes) plus one
    * larger than the whole text, and require the entry list to
    * match from_string exactly.  The window logic (tail retention,
    * line termination) has its off-by-ones exercised
    * hardest by the 1-byte case. */
   static const char *cfgtext =
         "alpha = \"1\"\n"
         "# comment line\n"
         "beta = \"two words\"\n"
         "   gamma   =   bare\r\n"
         "delta = \"has # inside\"\n"
         "epsilon = \"\"\n"
         "zeta = last_line_without_newline";
   static const size_t packets[] = { 1, 7, 4096 };
   size_t pi;

   for (pi = 0; pi < sizeof(packets) / sizeof(packets[0]); pi++)
   {
      size_t off;
      size_t text_len            = strlen(cfgtext);
      char *copy                 = strdup(cfgtext);
      config_file_t *slurped     = config_file_new_from_string(copy, NULL);
      config_file_stream_t *st   = config_file_stream_new(NULL);
      config_file_t *streamed    = NULL;
      struct config_file_entry a;
      struct config_file_entry b;
      bool more_a, more_b;

      free(copy);
      if (!slurped || !st)
         abort();

      for (off = 0; off < text_len; off += packets[pi])
      {
         size_t n = (text_len - off < packets[pi])
               ? (text_len - off) : packets[pi];
         if (!config_file_stream_push(st, cfgtext + off, n))
            abort();
      }
      if (!(streamed = config_file_stream_finish(st)))
         abort();

      more_a = config_get_entry_list_head(slurped, &a);
      more_b = config_get_entry_list_head(streamed, &b);
      while (more_a && more_b)
      {
         if (       !!a.key   != !!b.key
               ||   !!a.value != !!b.value
               || (a.key   && strcmp(a.key,   b.key))
               || (a.value && strcmp(a.value, b.value)))
         {
            printf("[FAILED] stream/packet=%u entry mismatch: [%s]=[%s] vs [%s]=[%s]\n",
                  (unsigned)packets[pi],
                  a.key ? a.key : "(null)", a.value ? a.value : "(null)",
                  b.key ? b.key : "(null)", b.value ? b.value : "(null)");
            abort();
         }
         more_a = config_get_entry_list_next(&a);
         more_b = config_get_entry_list_next(&b);
      }
      if (more_a != more_b)
      {
         printf("[FAILED] stream/packet=%u entry count mismatch\n",
               (unsigned)packets[pi]);
         abort();
      }

      config_file_free(slurped);
      config_file_free(streamed);
   }
   printf("[SUCCESS] streamed parse matches from_string at packet sizes 1/7/4096\n");
}

static void test_config_file_stream_nul_ends_stream(void)
{
   /* An embedded NUL must end the stream the way it ends the slurp
    * path's line walk: the truncated line parses as final, and
    * everything after - even in later packets - is dropped.  Push
    * byte-at-a-time so a packet boundary is guaranteed to fall
    * between the NUL and the later lines (the divergent case the
    * clamp exists for). */
   static const char raw[] = "a = \"1\"\nb\0c = \"2\"\nd = \"3\"\n";
   size_t raw_len          = sizeof(raw) - 1; /* keep embedded NUL */
   config_file_stream_t *st = config_file_stream_new(NULL);
   config_file_t *conf;
   char *out               = NULL;
   size_t i;

   if (!st)
      abort();
   for (i = 0; i < raw_len; i++)
      if (!config_file_stream_push(st, raw + i, 1))
         abort();
   if (!(conf = config_file_stream_finish(st)))
      abort();

   if (!config_get_string(conf, "a", &out))
   {
      printf("[FAILED] NUL-ended stream lost the entry before the NUL\n");
      abort();
   }
   free(out);
   out = NULL;
   if (config_get_string(conf, "d", &out) || config_get_string(conf, "c", &out))
   {
      printf("[FAILED] NUL-ended stream parsed entries past the NUL\n");
      abort();
   }
   printf("[SUCCESS] embedded NUL ends the stream with slurp semantics\n");
   config_file_free(conf);
}

static void test_config_file_pathless_reference_no_crash(void)
{
   /* '#reference' in a pathless string config previously handed a
    * NULL base path to fill_pathname_abbreviated_or_relative,
    * whose strlcpy runs strlen on it - UB found by the
    * differential fuzzer.  The reference must now be recorded
    * verbatim. */
   char *copy         = strdup("#reference \"some/other.cfg\"\nfoo = \"bar\"\n");
   config_file_t *cfg = config_file_new_from_string(copy, NULL);

   const char *path;
   free(copy);
   if (!cfg)
      abort();
   path = config_file_next_reference(cfg, NULL);
   if (!path || strcmp(path, "some/other.cfg"))
   {
      printf("[FAILED] pathless #reference not recorded verbatim (got %s)\n",
            path ? path : "(none)");
      abort();
   }
   /* Appending a borrowed path grows the same storage it came from. */
   if (config_file_add_reference(cfg, path) != strlen("some/other.cfg"))
      abort();
   path = config_file_next_reference(cfg, NULL);
   if (!path || !(path = config_file_next_reference(cfg, path))
         || strcmp(path, "some/other.cfg") || config_file_next_reference(cfg, path))
      abort();
   printf("[SUCCESS] pathless '#reference' recorded verbatim without UB\n");
   config_file_free(cfg);
}

static void test_config_file_stream_reference(void)
{
   static const char text[] = "#reference \"dir/one two.cfg\"\n";
   static const char more[] =
      "#reference \"second.cfg\"\n"
      "plain = first\ntabs\t=\tsecond#comment\r\n"
      "quoted = \"a#b\"\nempty = \nlast =#tail";
   config_file_stream_t *stream = config_file_stream_new(NULL);
   const char *path;
   config_file_t *cfg;
   if (!stream || !config_file_stream_push(stream, text, sizeof(text) - 1)
         || !config_file_stream_push(stream, more, sizeof(more) - 1))
      abort();
   cfg = config_file_stream_finish(stream);
   if (!cfg || config_file_add_reference(cfg, "third.cfg") != 9
         || !(path = config_file_next_reference(cfg, NULL))
         || strcmp(path, "dir/one two.cfg")
         || !(path = config_file_next_reference(cfg, path))
         || strcmp(path, "second.cfg")
         || !(path = config_file_next_reference(cfg, path))
         || strcmp(path, "third.cfg")
         || config_file_next_reference(cfg, path)
         || !cfg->entries || cfg->entries->key || cfg->entries->value
         || cfg->entries->key_len || cfg->entries->value_len
         || !config_get_entry(cfg, "quoted")
         || strcmp(config_get_entry(cfg, "quoted")->value, "a#b")
         || !config_get_entry(cfg, "plain")
         || strcmp(config_get_entry(cfg, "plain")->value, "first")
         || !config_get_entry(cfg, "tabs")
         || strcmp(config_get_entry(cfg, "tabs")->value, "second")
         || !config_get_entry(cfg, "empty")
         || *config_get_entry(cfg, "empty")->value
         || !config_get_entry(cfg, "last")
         || *config_get_entry(cfg, "last")->value)
      abort();
   config_file_free(cfg);
}

static void test_config_file_long_reference_kept(void)
{
   /* A '#reference' is recorded relative to (or abbreviated against)
    * the referencing file; the recorded path must survive whole even
    * when it is longer than a single path component limit. */
   const char *tmp = "cfg_long_ref.cfg";
   const char *actual;
   char ref[320];
   FILE *f;
   config_file_t *cfg;
   size_t i;

   for (i = 0; i < 300; i++)
      ref[i] = 'q';
   strcpy(ref + 300, PATH_DEFAULT_SLASH() "b.cfg");

   if (!(f = fopen(tmp, "w")))
      abort();
   fprintf(f, "#reference \"%s\"\nfoo = \"bar\"\n", ref);
   fclose(f);

   if (!(cfg = config_file_new(tmp)))
      abort();
   actual = config_file_next_reference(cfg, NULL);
   if (actual && actual[0] == '.' && (actual[1] == '/' || actual[1] == '\\'))
      actual += 2;
   if (!actual || strcmp(actual, ref))
   {
      printf("[FAILED] long #reference recorded as %zu bytes, wanted %zu: %s\n",
            actual ? strlen(actual) : (size_t)0,
            strlen(ref), actual ? actual : "(none)");
      abort();
   }
   printf("[SUCCESS] %zu-byte '#reference' recorded whole\n", strlen(ref));
   config_file_free(cfg);
   remove(tmp);
}

static void test_config_file_borrowed_entry_lifecycle(void)
{
   /* Path-loaded entries borrow their strings from the adopted file
    * buffer.  Exercise every mutation path against borrowed
    * entries - overwrite (must not free borrowed storage), unset
    * (same), append pilfering (buffers must travel), then teardown
    * (borrowed skipped, owned freed, buffers released) - under the
    * suite's sanitizers this catches any wrong free or dangling
    * borrow. */
   const char *tmp_a = "cfg_borrow_a.cfg";
   const char *tmp_b = "cfg_borrow_b.cfg";
   FILE *f;
   config_file_t *cfg;
   char *out = NULL;

   f = fopen(tmp_a, "w");
   fprintf(f, "alpha = \"one\"\nbeta = \"two\"\ngamma = \"three\"\n");
   fclose(f);
   f = fopen(tmp_b, "w");
   fprintf(f, "beta = \"TWO\"\ndelta = \"four\"\n");
   fclose(f);

   if (!(cfg = config_file_new(tmp_a)))
      abort();

   /* Overwrite a borrowed value with an owned one, twice */
   config_set_string(cfg, "alpha", "replaced");
   config_set_string(cfg, "alpha", "replaced-again");
   if (!config_get_string(cfg, "alpha", &out) || strcmp(out, "replaced-again"))
      abort();
   free(out);
   out = NULL;

   /* Unset a borrowed entry */
   config_unset(cfg, "gamma");
   if (config_get_entry(cfg, "gamma"))
      abort();

   /* Append a second borrowed config: its buffers must move over */
   if (!config_append_file(cfg, tmp_b))
      abort();
   if (!config_get_string(cfg, "delta", &out) || strcmp(out, "four"))
      abort();
   free(out);
   out = NULL;
   if (!config_get_string(cfg, "beta", &out) || strcmp(out, "TWO"))
      abort();
   free(out);
   out = NULL;

   /* New owned entry alongside borrowed ones */
   config_set_string(cfg, "epsilon", "five");

   config_file_free(cfg);
   remove(tmp_a);
   remove(tmp_b);
   printf("[SUCCESS] borrowed-entry lifecycle (set/unset/append/free) clean\n");
}

static void test_config_file_take_string(void)
{
   /* take_string must parse identically to from_string on the same
    * bytes while owning the buffer (entries borrow from it), and
    * mutation after the take must behave like any borrowed conf. */
   static const char *cfgtext =
         "one = \"1\"\ntwo = \"double # inside\"\n   three = bare\nfour = \"\"\n";
   char *copy_a               = strdup(cfgtext);
   char *copy_b               = strdup(cfgtext);
   config_file_t *ref         = config_file_new_from_string(copy_a, NULL);
   config_file_t *took        = config_file_new_take_string(copy_b,
         strlen(cfgtext), NULL);
   struct config_file_entry ea;
   struct config_file_entry eb;
   bool ma, mb;
   char *out = NULL;

   free(copy_a); /* from_string copied; take_string owns copy_b now */
   if (!ref || !took)
      abort();

   ma = config_get_entry_list_head(ref, &ea);
   mb = config_get_entry_list_head(took, &eb);
   while (ma && mb)
   {
      if (     strcmp(ea.key, eb.key)
            || strcmp(ea.value, eb.value))
      {
         printf("[FAILED] take_string mismatch: [%s]=[%s] vs [%s]=[%s]\n",
               ea.key, ea.value, eb.key, eb.value);
         abort();
      }
      ma = config_get_entry_list_next(&ea);
      mb = config_get_entry_list_next(&eb);
   }
   if (ma != mb)
      abort();

   /* Mutate through the API against the borrowed storage */
   config_set_string(took, "two", "owned-now");
   config_unset(took, "three");
   if (!config_get_string(took, "two", &out) || strcmp(out, "owned-now"))
      abort();
   free(out);

   config_file_free(ref);
   config_file_free(took);
   printf("[SUCCESS] take_string parses identically and owns its buffer\n");
}

static void test_config_userdata_arrays(void)
{
   struct config_file_userdata usr = { NULL, { "filter0", "filter" } };
   const float fallback = 3.5f;
   float *floats;
   int *ints;
   unsigned n;
   char text[] =
         "filter0_gain = \" 1.5  -2  \"\n"
         "filter_gain = \"10\"\n"
         "filter_steps = \"0x10  -3\"\n"
         "filter0_empty = \"\"\n"
         "filter_empty = \"42\"\n";
   usr.conf = config_file_new_from_string(text, NULL);
   if (!usr.conf)
      abort();

   if (config_userdata_get_float_array(&usr, "empty", &floats, &n,
            &fallback, 1) || n != 1 || floats[0] != fallback)
      abort();
   free(floats);
   if (!config_userdata_get_int_array(&usr, "empty", &ints, &n, NULL, 0)
         || n || ints)
      abort();

   if (!config_userdata_get_float_array(&usr, "gain", &floats, &n, NULL, 0)
         || n != 2)
      abort();
   if (!config_userdata_get_int_array(&usr, "steps", &ints, &n, NULL, 0)
         || n != 2)
      abort();
   config_file_free(usr.conf);
   if (floats[0] != 1.5f || floats[1] != -2.0f
         || ints[0] != 16 || ints[1] != -3)
      abort();
   free(floats);
   free(ints);
   printf("[SUCCESS] numeric arrays respect prefix priority and own their results\n");
}

static void test_config_array_copy(void)
{
   config_file_t *cfg = config_file_new_alloc();
   char buf[6];
   char *large = (char*)malloc(65537);
   size_t len;
   if (!cfg || !large)
      abort();
   config_set_string(cfg, "key", "abcd");
   for (len = 0; len <= sizeof(buf); len++)
   {
      size_t copied = len > 4 ? 4 : (len ? len - 1 : 0);
      memset(buf, '!', sizeof(buf));
      if (config_get_array(cfg, "key", buf, len) != (len > 4)
            || memcmp(buf, "abcd", copied)
            || (len && buf[copied] != '\0')
            || buf[len ? copied + 1 : 0] != '!')
         abort();
   }
   config_get_entry(cfg, "key")->value_len = 0;
   if (!config_get_array(cfg, "key", buf, sizeof(buf)) || strcmp(buf, "abcd"))
      abort();
   config_set_string(cfg, "key", "");
   if (!config_get_array(cfg, "key", buf, 1) || buf[0])
      abort();

   /* Exercise both sides of the uint16_t cache limit. */
   memset(large, 'x', 65536);
   for (len = 65536; len >= 65535; len--)
   {
      large[len] = '\0';
      config_set_string(cfg, "key", large);
      if (config_get_array(cfg, "key", buf, sizeof(buf)) || strcmp(buf, "xxxxx"))
         abort();
      if (!config_get_array(cfg, "key", large, len + 1)
            || large[len] || large[len - 1] != 'x')
         abort();
   }
   free(large);
   config_file_free(cfg);
}

static void test_config_taken_getters(config_file_t *cfg, const char *key)
{
   char buf[16] = "unchanged";
   char ch = 'x';
   int i = 3;
   unsigned u = 4;
   size_t n = 5;
   float f = 6;
   double d = 7;
   bool b = true;
#if defined(__STDC_VERSION__) && __STDC_VERSION__>=199901L
   uint64_t wide = 8;
   if (config_get_uint64(cfg, key, &wide) || wide != 8)
      abort();
#endif
   if (config_get_int(cfg, key, &i) || i != 3
         || config_get_uint(cfg, key, &u) || u != 4
         || config_get_hex(cfg, key, &u) || u != 4
         || config_get_size_t(cfg, key, &n) || n != 5
         || config_get_float(cfg, key, &f) || f != 6
         || config_get_double(cfg, key, &d) || d != 7
         || config_get_bool(cfg, key, &b) || !b
         || config_get_char(cfg, key, &ch) || ch != 'x'
         || config_get_array(cfg, key, buf, sizeof(buf))
         || config_get_path(cfg, key, buf, sizeof(buf))
         || strcmp(buf, "unchanged"))
      abort();
}

static void test_config_prefixed_getters(void)
{
   static const char *inputs[] = {
      "0", "00", "077", "077777777", "08", "0x", "0X", "0x1g",
      "0xAf", "0XaBcDeF0", "0xffffffff", "0x100000000", "FFFFFFFF",
      "aBcd", "-012", "-0x1", "+0x42", " 012", "0x1 ", "0x+1"
   };
   config_file_t *cfg = config_file_new_alloc();
   unsigned i;
   if (!cfg)
      abort();
   for (i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++)
   {
      unsigned base;
      config_set_string(cfg, "key", inputs[i]);
      for (base = 0; base <= 16; base += 16)
      {
         char *end;
         unsigned long expected;
         unsigned value = 42;
         bool ok;
         bool valid;
         errno = 0;
         expected = strtoul(inputs[i], &end, base);
         valid = !errno && end != inputs[i] && !*end && expected <= UINT_MAX;
         ok = base ? config_get_hex(cfg, "key", &value)
                   : config_get_uint(cfg, "key", &value);
         if (ok != valid || value != (valid ? (unsigned)expected : 42))
            abort();
      }
   }
   config_file_free(cfg);
}

static void test_config_single_digit_getters(void)
{
   config_file_t *cfg = config_file_new_alloc();
   static const char inputs[] = "0123456789+-x/: ";
   unsigned i;
   if (!cfg)
      abort();
   for (i = 0; inputs[i]; i++)
   {
      int n = 42;
      unsigned u = 42;
      size_t z = 42;
      bool valid = i < 10;
      unsigned expected = valid ? i : 42;
      config_set_char(cfg, "key", inputs[i]);
      if (config_get_int(cfg, "key", &n) != valid || n != (int)expected
            || config_get_uint(cfg, "key", &u) != valid || u != expected
            || config_get_size_t(cfg, "key", &z) != valid || z != expected)
         abort();
#if defined(__STDC_VERSION__) && __STDC_VERSION__>=199901L
      {
         uint64_t wide = 42;
         if (config_get_uint64(cfg, "key", &wide) != valid || wide != expected)
            abort();
      }
#endif
      if (valid)
      {
         config_get_entry(cfg, "key")->value_len = 0;
         u = 42;
         if (!config_get_uint(cfg, "key", &u) || u != i)
            abort();
      }
   }
   config_file_free(cfg);
}

static void test_config_decimal_getters(void)
{
   config_file_t *cfg = config_file_new_alloc();
   size_t n;
   unsigned u = 42;
   int i;
   if (!cfg)
      abort();
   config_set_string(cfg, "key", "1234");
   errno = ERANGE;
   if (!config_get_size_t(cfg, "key", &n) || n != 1234 || errno)
      abort();
   config_set_string(cfg, "key", "-1234");
   if (!config_get_int(cfg, "key", &i) || i != -1234)
      abort();
   config_set_string(cfg, "key", "-1");
   if (config_get_uint(cfg, "key", &u) != (ULONG_MAX == UINT_MAX)
         || u != (ULONG_MAX == UINT_MAX ? UINT_MAX : 42))
      abort();
   config_set_string(cfg, "key", "012");
   if (!config_get_uint(cfg, "key", &u) || u != 10)
      abort();
   config_set_string(cfg, "key", "08");
   if (config_get_uint(cfg, "key", &u) || u != 10)
      abort();
   config_set_string(cfg, "key", "0x12");
   if (!config_get_int(cfg, "key", &i) || i != 18)
      abort();
   config_file_free(cfg);
}

static void test_config_take_string(void)
{
   /* config_take_string exists because core_info's historical idiom
    * - lift entry->value out of the entry, NULL it, free it later -
    * corrupts the heap against borrowed entries: the pointer lands
    * in the middle of the conf's adopted file buffer (found as a
    * STATUS_HEAP_CORRUPTION crash in core_info_free on Windows).
    * The take must hand out a real allocation in both ownership
    * modes, outliving the conf. */
   const char *tmp_path = "cfg_take.cfg";
   FILE *f;
   config_file_t *cfg;
   char *taken_borrowed = NULL;
   char *taken_owned    = NULL;
   uint16_t len;
   struct config_entry_list *entry;

   f = fopen(tmp_path, "w");
   fprintf(f, "borrowed_key = \"from file\"\nempty_key = \"\"\n");
   fclose(f);

   if (!(cfg = config_file_new(tmp_path)))   /* borrowed entries */
      abort();
   config_set_string(cfg, "owned_key", "from set");

   /* Borrowed: must be copied out */
   if (     !(taken_borrowed = config_take_string_cached(cfg, "borrowed_key", &len))
         || len != sizeof("from file") - 1
         || strcmp(taken_borrowed, "from file"))
      abort();
   /* Owned: stolen; either way the entry is emptied */
   if (     !(taken_owned = config_take_string_cached(cfg, "owned_key", &len))
         || len != sizeof("from set") - 1
         || strcmp(taken_owned, "from set"))
      abort();
   if (     !(entry = config_get_entry(cfg, "borrowed_key"))
         || entry->value)
      abort();
   test_config_taken_getters(cfg, "borrowed_key");
   test_config_taken_getters(cfg, "owned_key");
   /* Missing and empty: NULL, entry untouched */
   if (config_take_string_cached(cfg, "no_such_key", &len) || len)
      abort();
   len = 1;
   if (config_take_string_cached(cfg, "empty_key", &len) || len)
      abort();
   if (     !(entry = config_get_entry(cfg, "empty_key"))
         || !entry->value)
      abort();

   /* Lengths beyond the cache limit must not truncate the value. */
   {
      char *large = (char*)malloc(65537);
      char *taken;
      if (!large)
         abort();
      memset(large, 'x', 65536);
      large[65536] = '\0';
      config_set_string(cfg, "large", large);
      if (!config_get_string(cfg, "large", &taken) || strcmp(taken, large))
         abort();
      free(taken);
      taken = config_take_string_cached(cfg, "large", &len);
      if (!taken || len || strcmp(taken, large))
         abort();
      free(taken);
      free(large);
   }

   /* The taken strings must outlive the conf and be free()-able:
    * under this suite's sanitizers, a borrowed pointer leaking
    * through here is a bad-free. */
   config_file_free(cfg);
   if (strcmp(taken_borrowed, "from file") || strcmp(taken_owned, "from set"))
      abort();
   free(taken_borrowed);
   free(taken_owned);
   remove(tmp_path);
   printf("[SUCCESS] config_take_string owns its result in both ownership modes\n");
}

static void test_config_entry_cached_lengths(void)
{
   /* key_len/value_len are consumed by the write path, so a stale
    * one silently writes a truncated or over-long line.  Walk every
    * entry after a parse and after each kind of mutation and assert
    * the cache either matches strlen exactly or is 0 ("unknown",
    * which readers must handle by measuring). */
   const char *tmp_path = "cfg_lens.cfg";
   FILE *f;
   config_file_t *cfg;
   struct config_file_entry it;
   bool more;
   int checked = 0;

   f = fopen(tmp_path, "w");
   fprintf(f, "short = \"1\"\n");
   fprintf(f, "longer_key_name = \"a rather longer value with spaces\"\n");
   fprintf(f, "bare = unquoted\n");
   fprintf(f, "empty = \"\"\n");
   fclose(f);

   if (!(cfg = config_file_new(tmp_path)))
      abort();

   /* Mutations: overwrite a parsed (borrowed) value, add a fresh
    * owned entry, overwrite that again, and unset one. */
   config_set_string(cfg, "short", "replaced with something longer");
   config_set_string(cfg, "added", "brand new");
   config_set_string(cfg, "added", "shorter");
   config_unset(cfg, "bare");

   {
      const struct config_entry_list *e;
      for (e = cfg->entries; e; e = e->next)
      {
         if (e->key)
         {
            if (e->key_len && e->key_len != (uint16_t)strlen(e->key))
            {
               printf("[FAILED] key_len %u != strlen %u for [%s]\n",
                     (unsigned)e->key_len, (unsigned)strlen(e->key), e->key);
               abort();
            }
            checked++;
         }
         else if (e->key_len)
            abort();   /* no key, but a cached key length */

         if (e->value)
         {
            if (e->value_len && e->value_len != (uint16_t)strlen(e->value))
            {
               printf("[FAILED] value_len %u != strlen %u for [%s]\n",
                     (unsigned)e->value_len, (unsigned)strlen(e->value),
                     e->key ? e->key : "?");
               abort();
            }
         }
         else if (e->value_len)
            abort();   /* no value, but a cached value length */
      }
   }
   if (checked < 4)
      abort();

   /* And the write path must still round-trip: read the dump back
    * and confirm the values survive intact. */
   if (!config_file_write(cfg, "cfg_lens_out.cfg", false))
      abort();
   config_file_free(cfg);

   if (!(cfg = config_file_new("cfg_lens_out.cfg")))
      abort();
   more = config_get_entry_list_head(cfg, &it);
   while (more)
   {
      if (!it.key || !it.value)
         abort();
      more = config_get_entry_list_next(&it);
   }
   {
      char *v = NULL;
      if (     !config_get_string(cfg, "short", &v)
            || strcmp(v, "replaced with something longer"))
         abort();
      free(v);
      v = NULL;
      if (     !config_get_string(cfg, "longer_key_name", &v)
            || strcmp(v, "a rather longer value with spaces"))
         abort();
      free(v);
   }
   config_file_free(cfg);
   remove(tmp_path);
   remove("cfg_lens_out.cfg");
   printf("[SUCCESS] cached entry lengths agree with strlen and round-trip\n");
}

static struct { const char *name; const char *data; } test_io_members[] =
{
   { "root.cfg",
     "a = \"1\"\n#include \"sub.cfg\"\nc = \"3\"\n" },
   { "sub.cfg", "b = \"2\"\n#include \"empty.cfg\"\n#include \"nested.cfg\"\n" },
   { "empty.cfg", "# no settings\n" },
   { "refs.cfg",
     "#reference \"one.cfg\"\n#include \"last.cfg\"\n#reference \"two.cfg\"\n" },
   { "tiny.cfg", "a = 1\n#include \"last.cfg\"\nb = 2\n" },
   { "repeated.cfg",
     "#include \"first.cfg\"\n#include \"second.cfg\"\n"
     "#include \"missing.cfg\"\n#include \"second.cfg\"\n" },
   { "first.cfg", "shared = first\n" },
   { "second.cfg", "shared = second\nshared = ignored\n" },
   { "siblings.cfg",
     "#include \"sub.cfg\"\n#include \"missing.cfg\"\n"
     "#include \"blank.cfg\"\n#include \"last.cfg\"\n" },
   { "blank.cfg", "" },
   { "last.cfg", "last = \"yes\"\n" },
   { "nested.cfg", "nested = \"yes\"\n" },
   { NULL, NULL }
};
static int test_io_reads = 0;

static char *test_io_read_file(const char *path, int64_t *len, void *ud)
{
   const char *base = path_basename(path);
   size_t i;
   for (i = 0; test_io_members[i].name; i++)
      if (!strcmp(test_io_members[i].name, base))
      {
         size_t n  = strlen(test_io_members[i].data);
         char  *out = (char*)malloc(n + 1);
         if (!out)
            return NULL;
         memcpy(out, test_io_members[i].data, n + 1);
         if (len)
            *len = (int64_t)n;
         test_io_reads++;
         return out;
      }
   return NULL;
}

static int test_io_frees;

static void test_io_free_file(char *buf, void *ud)
{
   test_io_frees++;
   free(buf);
}

static unsigned test_include_callbacks;

static void test_include_entry(char *key, char *value)
{
   if (strcmp(key, "shared")
         || strcmp(value, test_include_callbacks ? "second" : "first"))
      abort();
   test_include_callbacks++;
}

static void test_config_file_per_config_io(void)
{
   /* A config whose text is in hand while the files it includes are not
    * reachable by path - an archive member is the motivating case.  With
    * the default io the include resolves to a path beside the archive
    * and is silently dropped; with a caller-supplied io it resolves
    * through that io, and the process-wide default is not disturbed,
    * which is what lets a task thread do this safely. */
   const char *path;
   static const config_file_io_t io =
   { test_io_read_file, test_io_free_file, NULL };
   const config_file_io_t *before = config_file_get_io_default();
   config_file_t *conf;
   char *buf;

   /* Default io: the include cannot be found, so 'b' is absent while
    * the config's own entries are still parsed. */
   buf  = strdup(test_io_members[0].data);
   if (!(conf = config_file_new_take_string(buf, 0, "/nowhere/pack.zip#root.cfg")))
      abort();
   if (!config_get_entry(conf, "a") || !config_get_entry(conf, "c"))
      abort();
   if (config_get_entry(conf, "b"))
      abort();   /* nothing should have satisfied the include */
   config_file_free(conf);

   /* Caller-supplied io: the include resolves. */
   test_io_reads = 0;
   test_io_frees = 0;
   buf  = strdup(test_io_members[0].data);
   if (!(conf = config_file_new_take_string_with_io(buf, 0,
         "/nowhere/pack.zip#root.cfg", &io)))
      abort();
   if (     !config_get_entry(conf, "a")
         || !config_get_entry(conf, "b")
         || !config_get_entry(conf, "c"))
      abort();
   /* Only the comment-only child can release its input immediately. */
   if (test_io_reads != 3 || test_io_frees != 1
         || !config_get_entry(conf, "nested")
         || !config_get_entry(conf, "nested")->readonly
         || !config_get_entry(conf, "b")->readonly
         || config_get_entry(conf, "c")->readonly)
      abort();
   config_file_free(conf);

   if (test_io_frees != test_io_reads)
      abort();

   /* And a path load served entirely by the io, includes and all. */
   if (!(conf = config_file_new_with_io("root.cfg", &io)))
      abort();
   if (!config_get_entry(conf, "b"))
      abort();
   config_file_free(conf);

   /* The include and both references share a temporary path buffer. */
   if (!(conf = config_file_new_with_io("refs.cfg", &io))
         || !(path = config_file_next_reference(conf, NULL))
         || !strstr(path, "one.cfg")
         || !(path = config_file_next_reference(conf, path))
         || !strstr(path, "two.cfg")
         || config_file_next_reference(conf, path))
      abort();
   config_file_free(conf);

   /* Three parent lines and a one-entry include fit in one block.
    * Growing the pool afterwards must preserve the borrowed entry. */
   if (!(conf = config_file_new_with_io("tiny.cfg", &io))
         || !conf->entry_pool || conf->entry_pool->next
         || conf->entry_pool->used != 4)
      abort();
   config_set_string(conf, "added", "after");
   if (!config_get_entry(conf, "added") || !config_get_entry(conf, "b")
         || !config_get_entry(conf, "last")
         || !config_get_entry(conf, "last")->readonly
         || strcmp(config_get_entry(conf, "last")->value, "yes"))
      abort();
   config_file_free(conf);

   /* Nested resolution must not overwrite the path used by siblings.
    * Empty files release their buffers immediately, missing files
    * supply none, and the next include must still load. */
   test_io_reads = test_io_frees = 0;
   if (!(conf = config_file_new_with_io("siblings.cfg", &io))
         || test_io_reads != 6 || test_io_frees != 2
         || !config_get_entry(conf, "nested")
         || !config_get_entry(conf, "last"))
      abort();
   /* A failed reload keeps the old path. A successful one replaces it
    * without invalidating entries borrowed from the earlier file. */
   if (config_file_load_file(conf, "missing.cfg", NULL) != 1
         || strcmp(conf->path, "siblings.cfg")
         || config_file_load_file(conf, "root.cfg", NULL)
         || strcmp(conf->path, "root.cfg")
         || !config_get_entry(conf, "last") || !config_get_entry(conf, "a"))
      abort();
   config_file_free(conf);
   if (test_io_frees != test_io_reads)
      abort();

   /* Each file reports its own first occurrence to the callback.
    * The merged map must still prefer the first included file. */
   {
      config_file_cb_t cb = {test_include_entry};
      struct config_entry_list *entry;
      test_include_callbacks = 0;
      if (!(conf = config_file_new_with_io(NULL, &io))
            || config_file_load_file(conf, "repeated.cfg", &cb)
            || test_include_callbacks != 3
            || !(entry = config_get_entry(conf, "shared"))
            || !entry->readonly || strcmp(entry->value, "first"))
         abort();
      config_file_free(conf);
   }

   /* A NULL io is refused rather than silently falling back. */
   if (config_file_new_with_io("root.cfg", NULL))
      abort();

   if (config_file_get_io_default() != before)
      abort();   /* the global must be untouched throughout */

   printf("[SUCCESS] per-config io resolves includes without touching the default\n");
}

/* Regression: config_file_append_conf() into an EMPTY destination
 * left conf->entries non-NULL with conf->tail still NULL.  The parser's insert path does "if (conf->entries)
 * conf->tail->next = list", so the next load through the same conf
 * dereferenced NULL; config_set_string() under
 * CONF_FILE_FLG_GUARANTEED_NO_DUPLICATES fell back to
 * last = conf->entries and spliced onto the head, orphaning
 * everything behind it.  The matrix below covers both destination
 * shapes against both donor shapes, and then uses the result. */
static config_file_t *cfg_from(const char *text)
{
   char *copy         = strdup(text);
   config_file_t *cfg = config_file_new_from_string(copy, NULL);
   free(copy);
   if (!cfg)
      abort();
   return cfg;
}

static size_t cfg_count(config_file_t *cfg)
{
   const struct config_entry_list *e;
   size_t n = 0;
   for (e = cfg->entries; e; e = e->next)
      if (e->key)
         n++;
   return n;
}

static void cfg_check_tail(config_file_t *cfg, const char *what)
{
   const struct config_entry_list *e;
   const struct config_entry_list *last = NULL;
   for (e = cfg->entries; e; e = e->next)
      last = e;
   if (cfg->tail != last)
   {
      printf("[FAILED] %s: conf->tail is not the last list node\n", what);
      abort();
   }
   if (cfg->entries && !cfg->tail)
   {
      printf("[FAILED] %s: non-empty list with NULL tail\n", what);
      abort();
   }
}

static void test_config_file_append_conf_tail_matrix(void)
{
   static const char *shapes[2] = { "", "a = \"1\"\nb = \"2\"\n" };
   size_t d, n;

   for (d = 0; d < 2; d++)
   {
      for (n = 0; n < 2; n++)
      {
         config_file_t *dst = cfg_from(shapes[d]);
         config_file_t *src = cfg_from(n ? "c = \"3\"\nd = \"4\"\n" : "");
         size_t expect      = cfg_count(dst) + cfg_count(src);
         char *out          = NULL;

         if (!config_file_append_conf(dst, src))
            abort();
         cfg_check_tail(dst, "after append_conf");
         if (cfg_count(dst) != expect)
         {
            printf("[FAILED] append_conf lost entries (%u != %u)\n",
                  (unsigned)cfg_count(dst), (unsigned)expect);
            abort();
         }

         /* The two operations that consumed the stale tail. */
         config_set_string(dst, "appended", "yes");
         cfg_check_tail(dst, "after set following append_conf");
         if (cfg_count(dst) != expect + 1)
         {
            printf("[FAILED] set after append_conf orphaned the list\n");
            abort();
         }
         if (!config_get_string(dst, "appended", &out) || !out)
            abort();
         free(out);
         if (d || n)
         {
            const char *probe = d ? "a" : "c";
            out = NULL;
            if (!config_get_string(dst, probe, &out) || !out)
            {
               printf("[FAILED] key [%s] unreachable after append+set\n",
                     probe);
               abort();
            }
            free(out);
         }
         config_file_free(dst);
      }
   }
   printf("[SUCCESS] append_conf keeps tail/last valid in all four shapes\n");
}

static void test_config_merge_maps(void)
{
   config_file_t *dst = cfg_from("shared = parent\nlocal = kept\n");
   config_file_t *src = cfg_from("shared = donor\na = one\nb = two\n");
   struct config_index *map;
   struct config_entry_list *entry;
   unsigned i;
   char key[16];

   config_file_reserve(src, 64);
   map = src->entries_map;
   if (!config_file_append_conf(dst, src) || dst->entries_map != map
         || !(entry = config_get_entry(dst, "shared"))
         || strcmp(entry->value, "donor")
         || !(entry = config_get_entry(dst, "local"))
         || strcmp(entry->value, "kept"))
      abort();
   config_unset(dst, "shared");
   if (config_get_entry(dst, "shared") || !config_get_entry(dst, "b"))
      abort();
   config_file_free(dst);

   /* Duplicate-only appends at the growth threshold need no resize. */
   dst = config_file_new_alloc();
   src = config_file_new_alloc();
   if (!dst || !src)
      abort();
   map = dst->entries_map;
   for (i = 0; i < map->capacity / 2; i++)
   {
      sprintf(key, "key_%u", i);
      config_set_string(dst, key, "old");
      config_set_string(src, key, "new");
   }
   if (!config_file_append_conf(dst, src) || dst->entries_map != map
         || !(entry = config_get_entry(dst, "key_0"))
         || strcmp(entry->value, "new"))
      abort();
   config_file_free(dst);

   /* A larger donor at the growth threshold needs no new map when
    * the destination keys are a subset. A new key must still grow it. */
   for (i = 0; i < 2; i++)
   {
      unsigned j;
      size_t cap;
      dst = config_file_new_alloc();
      src = config_file_new_alloc();
      if (!dst || !src)
         abort();
      config_set_string(dst, "key_0", "old");
      if (i)
         config_set_string(dst, "local", "kept");
      map = src->entries_map;
      cap = map->capacity;
      for (j = 0; j < cap / 2; j++)
      {
         sprintf(key, "key_%u", j);
         config_set_string(src, key, "new");
      }
      if (!config_file_append_conf(dst, src)
            || dst->entries_map->count != cap / 2 + i
            || !(entry = config_get_entry(dst, "key_0"))
            || strcmp(entry->value, "new"))
         abort();
      if (!i && dst->entries_map != map)
         abort();
      if (i && (dst->entries_map->capacity <= cap
               || !(entry = config_get_entry(dst, "local"))
               || strcmp(entry->value, "kept")))
         abort();
      config_file_free(dst);
   }
}

/* Regression: config_get_config_path() passed conf->path straight to
 * strlcpy(), and a config built from a string has none. */
static void test_config_get_config_path_pathless(void)
{
   config_file_t *cfg = cfg_from("foo = \"bar\"\n");
   char buf[64];
   size_t len;

   memset(buf, 'x', sizeof(buf));
   len = config_get_config_path(cfg, buf, sizeof(buf));
   if (len != 0 || buf[0] != '\0')
   {
      printf("[FAILED] pathless config_get_config_path did not "
            "produce an empty string\n");
      abort();
   }
   config_file_free(cfg);
   printf("[SUCCESS] config_get_config_path handles a pathless config\n");
}

/* Regression: config_take_string() leaves the entry keyed and
 * valueless with value_len cleared, so the dump loop's
 * "value_len ? value_len : strlen(value)" fallback measured NULL. */
static void test_config_file_dump_after_take_string(void)
{
   config_file_t *cfg = cfg_from("kept = \"1\"\ntaken = \"2\"\n");
   char *taken        = config_take_string(cfg, "taken");
   FILE *sink         = tmpfile();

   if (!taken || strcmp(taken, "2") != 0)
      abort();
   free(taken);
   if (!sink)
      abort();
   if (!config_file_dump(cfg, sink, false))
   {
      printf("[FAILED] dump reported failure on a valid config\n");
      abort();
   }
   if (!config_file_dump(cfg, sink, true))
      abort();
   fclose(sink);
   config_file_free(cfg);
   printf("[SUCCESS] dump survives an entry emptied by "
         "config_take_string\n");
}

static void test_config_scalar_setters(void)
{
   static const unsigned hex[] = { 0, 9, 10, 15, 16, 0xabc, UINT_MAX };
   static const uint64_t numbers[] = {
      0, 9, 10, 99, 100, ((uint64_t)1 << 32) - 1,
      (uint64_t)1 << 32, (uint64_t)1 << 63, (uint64_t)-1
   };
   static const char *decimal[] = {
      "0", "9", "10", "99", "100", "4294967295", "4294967296",
      "9223372036854775808", "18446744073709551615"
   };
   config_file_t *cfg = config_file_new_alloc();
   struct config_entry_list *entry;
   unsigned i;
   if (!cfg)
      abort();
   for (i = 0; i < sizeof(hex) / sizeof(hex[0]); i++)
   {
      char expected[sizeof(unsigned) * CHAR_BIT + 1];
      size_t len = snprintf(expected, sizeof(expected), "%x", hex[i]);
      if (config_set_hex(cfg, "hex", hex[i]) != len
            || !(entry = config_get_entry(cfg, "hex"))
            || entry->value_len != len || strcmp(entry->value, expected))
         abort();
   }
   for (i = 0; i < sizeof(numbers) / sizeof(numbers[0]); i++)
   {
      size_t len = strlen(decimal[i]);
      if (config_set_uint64(cfg, "number", numbers[i]) != len
            || !(entry = config_get_entry(cfg, "number"))
            || entry->value_len != len || strcmp(entry->value, decimal[i]))
         abort();
   }
   for (i = 0; i <= 255; i++)
   {
      char expected[2];
      expected[0] = (char)i;
      expected[1] = '\0';
      if (config_set_char(cfg, "byte", expected[0]) != 1
            || !(entry = config_get_entry(cfg, "byte"))
            || entry->value_len != strlen(expected)
            || strcmp(entry->value, expected))
         abort();
   }
   config_file_free(cfg);
}

/* config_set_string() overwriting an existing value must leave the
 * entry consistent: new bytes, matching cached length, and the
 * borrowed flag cleared so the value is freed exactly once (checked
 * by the sanitizers CI runs this under). */
static void test_config_set_string_overwrite(void)
{
   config_file_t *cfg              = cfg_from("k = \"borrowed\"\n");
   struct config_entry_list *entry;
   char *out                       = NULL;
   char *owned;
   const char *borrowed;

   entry = config_get_entry(cfg, "k");
   if (!entry || !(entry->flags & CONF_ENTRY_FLG_VAL_BORROWED))
      abort();
   borrowed = entry->value;
   config_set_string(cfg, "k", "modified");
   if ((entry->flags & CONF_ENTRY_FLG_VAL_BORROWED)
         || strcmp(borrowed, "borrowed") || strcmp(entry->value, "modified"))
      abort();

   owned = entry->value;
   entry->readonly = true;
   cfg->flags &= ~CONF_FILE_FLG_MODIFIED;
   config_set_string(cfg, "k", "modified");
   if (!entry->readonly || (cfg->flags & CONF_FILE_FLG_MODIFIED))
      abort();
   /* A matching first byte still requires a full comparison. */
   config_set_string(cfg, "k", "modifies");
   if (entry->value != owned || strcmp(entry->value, "modifies")
         || entry->readonly || !(cfg->flags & CONF_FILE_FLG_MODIFIED))
      abort();
   entry->readonly = true;
   cfg->flags &= ~CONF_FILE_FLG_MODIFIED;
   config_set_string(cfg, "k", "updated!");
   if (entry->value != owned || strcmp(entry->value, "updated!")
         || entry->value_len != 8 || entry->readonly
         || !(cfg->flags & CONF_FILE_FLG_MODIFIED))
      abort();

   /* A shorter replacement may alias the old allocation. */
   config_set_string(cfg, "k", entry->value + 2);
   if (entry->value != owned || strcmp(entry->value, "dated!")
         || entry->value_len != 6)
      abort();
   config_set_string(cfg, "k", entry->value + 6);
   if (entry->value != owned || *entry->value || entry->value_len)
      abort();

   /* Grow back into the original buffer, then transfer ownership. */
   config_set_string(cfg, "k", "restored");
   if (entry->value != owned || strcmp(owned, "restored")
         || entry->value_len != 8 || (entry->flags & CONF_ENTRY_SPARE_MASK))
      abort();
   config_set_string(cfg, "k", "abc");
   out = config_take_string(cfg, "k");
   if (out != owned || strcmp(out, "abc")
         || (entry->flags & CONF_ENTRY_SPARE_MASK))
      abort();
   free(out);
   out = NULL;

   /* A large shrink can leave more free bytes than the count holds. */
   config_set_string(cfg, "k", "0123456789012345678901234567890123456789");
   owned = entry->value;
   config_set_string(cfg, "k", "");
   config_set_string(cfg, "k", "0123456789012345678901234567890");
   if (entry->value != owned || entry->value_len != 31
         || strcmp(owned, "0123456789012345678901234567890"))
      abort();
   config_set_string(cfg, "k", "x");
   config_set_string(cfg, "k", "01234567890123456789012345678901");
   if (entry->value_len != 32 || (entry->flags & CONF_ENTRY_SPARE_MASK))
      abort();

   config_set_string(cfg, "k", "replacement");
   if (!(entry = config_get_entry(cfg, "k")))
      abort();
   if (!entry->value || strcmp(entry->value, "replacement") != 0)
      abort();
   if (entry->value_len != strlen("replacement"))
   {
      printf("[FAILED] overwrite left a stale cached length\n");
      abort();
   }
   /* Same value again: must be a no-op, not a free-and-redup. */
   config_set_string(cfg, "k", "replacement");
   if (!config_get_string(cfg, "k", &out) || !out
         || strcmp(out, "replacement") != 0)
      abort();
   free(out);
   config_file_free(cfg);
   printf("[SUCCESS] config_set_string overwrite is consistent\n");
}

/* config_file_dump(sort=true) used to run a merge sort over the live
 * entry list and assign the result back to conf->entries, so saving a
 * config reordered it in memory.  The written order must be sorted;
 * the in-memory order must be exactly what the caller had.  Duplicate
 * keys are legal and the topmost wins on reload, so their relative
 * order is meaning and must survive the sort. */
static char *cfg_dump_to_string(config_file_t *cfg, bool sort)
{
   FILE *f    = tmpfile();
   char *out;
   long  size;

   if (!f)
      abort();
   if (!config_file_dump(cfg, f, sort))
      abort();
   fflush(f);
   if ((size = ftell(f)) < 0)
      abort();
   rewind(f);
   if (!(out = (char*)malloc((size_t)size + 1)))
      abort();
   if (size && fread(out, 1, (size_t)size, f) != (size_t)size)
      abort();
   out[size] = '\0';
   fclose(f);
   {
      /* The one made in memory, for a share, is the same */
      size_t text_len = 0;
      char *text      = config_file_dump_string(cfg, sort, &text_len);
      if (!text || strlen(text) != text_len || strcmp(text, out))
         abort();
      free(text);
   }
   return out;
}

static void test_config_file_dump_sort_is_side_effect_free(void)
{
   static const char *text = "zeta = \"1\"\nAlpha = \"2\"\n"
                             "dup = \"first\"\nmid = \"3\"\ndup = \"second\"\n";
   config_file_t *cfg      = cfg_from(text);
   const struct config_entry_list *e;
   char before[256];
   char after[256];
   char *dumped;
   size_t used             = 0;

   before[0] = '\0';
   for (e = cfg->entries; e; e = e->next)
      if (e->key)
         used += (size_t)snprintf(before + used, sizeof(before) - used,
               "%s,", e->key);

   dumped = cfg_dump_to_string(cfg, true);

   used      = 0;
   after[0]  = '\0';
   for (e = cfg->entries; e; e = e->next)
      if (e->key)
         used += (size_t)snprintf(after + used, sizeof(after) - used,
               "%s,", e->key);

   if (strcmp(before, after) != 0)
   {
      printf("[FAILED] dump(sort) reordered the live list: "
            "[%s] -> [%s]\n", before, after);
      abort();
    }
   cfg_check_tail(cfg, "after dump(sort)");

   /* Sorted output, case-insensitive, duplicates in original order. */
   if (strcmp(dumped,
            "Alpha = \"2\"\ndup = \"first\"\ndup = \"second\"\n"
            "mid = \"3\"\nzeta = \"1\"\n") != 0)
   {
      printf("[FAILED] unexpected sorted dump:\n%s", dumped);
      abort();
   }
   free(dumped);

   /* Unsorted dump must still follow list order. */
   dumped = cfg_dump_to_string(cfg, false);
   if (strcmp(dumped,
            "zeta = \"1\"\nAlpha = \"2\"\ndup = \"first\"\n"
            "mid = \"3\"\ndup = \"second\"\n") != 0)
   {
      printf("[FAILED] unexpected unsorted dump:\n%s", dumped);
      abort();
   }
   free(dumped);
   config_file_free(cfg);
   printf("[SUCCESS] dump(sort) sorts stably without touching the "
         "live list\n");
}

/* Characterisation, not endorsement: config_file.h says a setter
 * "will not write to entry if the entry was obtained from an
 * #include", and config_set_string() neither honours entry->readonly
 * nor leaves it set.  This pins the behaviour that ships today so
 * that changing it is a deliberate act with a visible diff here,
 * rather than something that drifts.  If the header is what should
 * win, this test is the one to invert. */
static void test_config_set_string_on_readonly_entry(void)
{
   config_file_t *cfg = cfg_from("inc = \"original\"\n");
   struct config_entry_list *entry;
   char *dumped;

   if (!(entry = config_get_entry(cfg, "inc")))
      abort();
   entry->readonly = true;   /* as config_file_add_child_list marks it */

   config_set_string(cfg, "inc", "overwritten");

   if (!entry->value || strcmp(entry->value, "overwritten") != 0)
   {
      printf("[FAILED] readonly-entry behaviour changed: value is "
            "now [%s] - update this test deliberately\n",
            entry->value ? entry->value : "(null)");
      abort();
   }
   if (entry->readonly)
   {
      printf("[FAILED] readonly-entry behaviour changed: the flag "
            "survived the set - update this test deliberately\n");
      abort();
   }
   /* Consequence worth seeing: the entry is no longer readonly, so
    * it is now serialised into files it was only included from. */
   dumped = cfg_dump_to_string(cfg, false);
   if (strcmp(dumped, "inc = \"overwritten\"\n") != 0)
   {
      printf("[FAILED] unexpected dump of a formerly readonly "
            "entry:\n%s", dumped);
      abort();
   }
   free(dumped);
   config_file_free(cfg);
   printf("[SUCCESS] setter-vs-#include semantics are pinned "
         "(current behaviour: the setter wins)\n");
}

/* The sort fallback runs only when the pointer array cannot be
 * allocated, so it would otherwise never execute under test.  It has
 * to produce byte-identical output to the array merge - same order,
 * same stability for duplicate keys - and it has to leave the list it
 * reordered internally consistent, which the old in-place sort did
 * not: it moved conf->entries and left conf->tail mid-list. */
extern bool config_file_force_linked_sort;

/* Compare uneven merge runs against the independent linked sort.
 * Repeated keys differ in case and carry their original ordinal. */
static void test_config_file_dump_runs(void)
{
   static const unsigned counts[] = { 15, 16, 17, 31, 32, 33, 63, 64, 65,
      513, 1536, 1537, 1539, 2047, 2048, 2049, 3072, 3073 };
   unsigned j;
   char *text = (char*)malloc(32 * 3073);
   if (!text)
      abort();
   for (j = 0; j < sizeof(counts) / sizeof(counts[0]); j++)
   {
      unsigned i;
      size_t used = 0;
      config_file_t *cfg;
      char *array, *linked, *ordered;
      for (i = 0; i < counts[j]; i++)
         used += snprintf(text + used, 32, "%c%02u = \"%u\"\n",
               (i & 1) ? 'k' : 'K', (i * 7) % 13, i);
      cfg = cfg_from(text);
      array = cfg_dump_to_string(cfg, true);
      config_file_force_linked_sort = true;
      linked = cfg_dump_to_string(cfg, true);
      config_file_force_linked_sort = false;
      ordered = cfg_dump_to_string(cfg, true);
      if (strcmp(array, linked) || strcmp(array, ordered))
         abort();
      free(ordered);
      free(linked);
      free(array);
      config_file_free(cfg);
   }
   free(text);
   printf("[SUCCESS] stable config dumps across merge boundaries\n");
}

/* The second run sorts before the first. With a tied boundary
 * the earlier spelling must still come first. Include a short right
 * run so shifting the left run involves overlapping ranges. */
static void test_config_file_separated_runs(void)
{
   static const unsigned lengths[] = { 1, 63, 64, 65, 127, 128 };
   unsigned j, tied;
   for (j = 0; j < sizeof(lengths) / sizeof(lengths[0]); j++)
      for (tied = 0; tied <= 1; tied++)
      {
         static char text[32 * 256];
         unsigned right = lengths[j];
         size_t used = 0;
         unsigned i;
         config_file_t *cfg;
         char *array, *linked;
         for (i = 0; i < 128; i++)
            used += snprintf(text + used, 32, "K%03u = left\n", right + i);
         for (i = 0; i < right; i++)
            used += snprintf(text + used, 32, "k%03u = right\n", i + tied);
         cfg = cfg_from(text);
         array = cfg_dump_to_string(cfg, true);
         config_file_force_linked_sort = true;
         linked = cfg_dump_to_string(cfg, true);
         config_file_force_linked_sort = false;
         if (strcmp(array, linked))
            abort();
         free(array);
         free(linked);
         config_file_free(cfg);
      }
}

static void test_config_file_dump_sort_fallback(void)
{
   static const char *text = "zeta = \"1\"\nAlpha = \"2\"\n"
                             "dup = \"first\"\nmid = \"3\"\ndup = \"second\"\n";
   config_file_t *cfg      = cfg_from(text);
   config_file_t *fb       = cfg_from(text);
   char *via_array;
   char *via_list;

   via_array = cfg_dump_to_string(cfg, true);

   config_file_force_linked_sort = true;
   via_list = cfg_dump_to_string(fb, true);
   config_file_force_linked_sort = false;

   if (strcmp(via_array, via_list) != 0)
   {
      printf("[FAILED] sort fallback disagrees with the array merge:\n"
            "--- array ---\n%s--- list ---\n%s", via_array, via_list);
      abort();
   }
   /* The fallback is allowed to reorder the list - that is its cost -
    * but not to leave it inconsistent. */
   cfg_check_tail(fb, "after the fallback sort");
   config_set_string(fb, "added", "x");
   cfg_check_tail(fb, "after a set following the fallback sort");
   {
      const struct config_entry_list *e;
      size_t n = 0;
      for (e = fb->entries; e; e = e->next)
         if (e->key)
            n++;
      if (n != 6)
      {
         printf("[FAILED] set after the fallback sort lost entries "
               "(%u != 6)\n", (unsigned)n);
         abort();
      }
   }
   free(via_array);
   free(via_list);
   config_file_free(cfg);
   config_file_free(fb);
   printf("[SUCCESS] zero-allocation sort fallback matches the array "
         "merge and leaves the list consistent\n");
}

/* conf->tail is the only tracker now, so the paths that extend the
 * list all have to write it: parse, append, set, include merge and
 * the sort fallback.  This exercises them in sequence through one
 * config and checks the invariant after each, which is what the two
 * drifting fields used to break.
 *
 * The GUARANTEED_NO_DUPLICATES leg is the cheat_manager.c shape:
 * parse a file, flag it, then set into it.  With two trackers that
 * dropped every parsed entry but the first. */
static void test_config_tail_is_single_authority(void)
{
   const char *inc_path  = "cfg_tail_inc.cfg";
   const char *main_path = "cfg_tail_main.cfg";
   config_file_t *cfg;
   config_file_t *donor;
   const struct config_entry_list *e;
   size_t n = 0;
   FILE *f;

   f = fopen(inc_path, "w");
   fprintf(f, "inc_a = \"1\"\ninc_b = \"2\"\nmain_a = \"shadow\"\n");
   fclose(f);
   f = fopen(main_path, "w");
   fprintf(f, "main_a = \"1\"\n#include \"cfg_tail_inc.cfg\"\nmain_b = \"2\"\n");
   fclose(f);

   if (!(cfg = config_file_new(main_path)))
      abort();
   cfg_check_tail(cfg, "after parse with an #include");

   donor = cfg_from("donor_a = \"1\"\n");
   if (!config_file_append_conf(cfg, donor))
      abort();
   cfg_check_tail(cfg, "after append_conf");

   /* No-duplicates fast path: appends onto the tail with no lookup. */
   cfg->flags |= CONF_FILE_FLG_GUARANTEED_NO_DUPLICATES;
   config_set_string(cfg, "fast_a", "1");
   config_set_string(cfg, "fast_b", "2");
   cfg_check_tail(cfg, "after two no-duplicate sets");
   cfg->flags &= (uint8_t)~CONF_FILE_FLG_GUARANTEED_NO_DUPLICATES;

   config_set_string(cfg, "slow_a", "1");
   cfg_check_tail(cfg, "after a lookup-path set");

   for (e = cfg->entries; e; e = e->next)
      if (e->key)
         n++;
   /* The included main_a remains in the list but loses in the map. */
   e = config_get_entry(cfg, "main_a");
   if (!e || e->readonly || strcmp(e->value, "1"))
      abort();
   if (n != 9)
   {
      printf("[FAILED] entries lost across the tail-writing paths "
            "(%u != 9)\n", (unsigned)n);
      abort();
   }
   if (     !config_get_entry(cfg, "inc_a")
         || !config_get_entry(cfg, "donor_a")
         || !config_get_entry(cfg, "fast_a")
         || !config_get_entry(cfg, "slow_a"))
   {
      printf("[FAILED] an entry became unreachable\n");
      abort();
   }
   config_file_free(cfg);
   remove(inc_path);
   remove(main_path);
   printf("[SUCCESS] conf->tail stays authoritative across parse, "
         "include, append and both set paths\n");
}

static void test_config_include_storage(void)
{
   static const char directive[] = "#include \"cfg_missing_path.cfg\"\n";
   static const char next[] = "later = \"overwrite the stream window\"\n";
   char input[sizeof(directive)];
   config_file_stream_t *stream;
   config_file_t *cfg;
   char *dumped;

   memcpy(input, directive, sizeof(input));
   cfg = config_file_new_from_string(input, NULL);
   memset(input, 'x', sizeof(input));
   if (!cfg)
      abort();
   dumped = cfg_dump_to_string(cfg, false);
   if (!strstr(dumped, directive))
      abort();
   free(dumped);
   config_file_free(cfg);

   stream = config_file_stream_new(NULL);
   if (!stream || !config_file_stream_push(stream, directive, sizeof(directive) - 1)
         || !config_file_stream_push(stream, next, sizeof(next) - 1)
         || !(cfg = config_file_stream_finish(stream)))
      abort();
   dumped = cfg_dump_to_string(cfg, false);
   if (!strstr(dumped, directive) || !strstr(dumped, next))
      abort();
   free(dumped);
   config_file_free(cfg);
}

static void test_config_include_batches(void)
{
   static const config_file_io_t io =
   { test_io_read_file, test_io_free_file, NULL };
   config_file_t *cfg;
   char *dumped;
   char *text = (char*)malloc(65536 + 64 * 41);
   size_t len = 0;
   unsigned i;
   if (!text)
      abort();
   /* The first path exceeds the compact length cache. Its original
    * spelling must survive even when resolution uses a shorter buffer. */
   len = snprintf(text, 64, "#include \"");
   memset(text + len, 'x', 65536);
   len += 65536;
   len += snprintf(text + len, 64, "\"\n");
   /* Cross multiple block boundaries. The nested directives in
    * sub.cfg must load their settings but stay out of this dump. */
   for (i = 0; i < 39; i++)
      len += snprintf(text + len, 64, "#include \"missing_%u.cfg\"\n", i);
   len += snprintf(text + len, 64, "#include \"sub.cfg\"\n");
   cfg = config_file_new_take_string_with_io(strdup(text), len, NULL, &io);
   if (!cfg || !config_get_entry(cfg, "nested"))
      abort();
   dumped = cfg_dump_to_string(cfg, true);
   if (strcmp(dumped, text))
      abort();
   free(dumped);
   config_file_free(cfg);
   free(text);
}

/* Includes are appended through conf->includes_tail rather than by
 * walking the list.  Their order is user-visible - config_file_dump()
 * writes the '#include' lines back in list order - so it has to
 * survive. struct config_include_list is private to config_file.c,
 * so the check goes through the serialised form, which is the part
 * that actually matters anyway. */
static void test_config_include_order_preserved(void)
{
   const char *paths[3] = { "cfg_inc_1.cfg",
                            "cfg_inc_2.cfg",
                            "cfg_inc_3.cfg" };
   const char *main_path = "cfg_inc_main.cfg";
   config_file_t *cfg;
   char *dumped;
   const char *p1;
   const char *p2;
   const char *p3;
   FILE *f;
   int i;

   for (i = 0; i < 3; i++)
   {
      f = fopen(paths[i], "w");
      fprintf(f, "k%d = \"%d\"\n", i, i);
      fclose(f);
   }
   f = fopen(main_path, "w");
   fprintf(f, "#include \"cfg_inc_1.cfg\"\n#include \"cfg_inc_2.cfg\"\n"
              "#include \"cfg_inc_3.cfg\"\n");
   fclose(f);

   if (!(cfg = config_file_new(main_path)))
      abort();
   dumped = cfg_dump_to_string(cfg, false);

   p1 = strstr(dumped, "#include \"cfg_inc_1.cfg\"");
   p2 = strstr(dumped, "#include \"cfg_inc_2.cfg\"");
   p3 = strstr(dumped, "#include \"cfg_inc_3.cfg\"");
   if (!p1 || !p2 || !p3)
   {
      printf("[FAILED] an #include went missing from the dump:\n%s",
            dumped);
      abort();
   }
   if (!(p1 < p2 && p2 < p3))
   {
      printf("[FAILED] #include lines came back out of order:\n%s",
            dumped);
      abort();
   }
   free(dumped);
   config_file_free(cfg);
   for (i = 0; i < 3; i++)
      remove(paths[i]);
   remove(main_path);
   printf("[SUCCESS] include order survives O(1) appending\n");
}

/* Setting a key a parsed config already holds must replace it, not
 * append a second copy: the file is written with both, and the first
 * of a duplicate pair is what wins on reload, so a duplicate-writing
 * save silently keeps the old value and grows the file by a copy
 * every time.  This is the cheat_manager.c save shape. */
static void test_config_set_over_parsed_keys_round_trips(void)
{
   config_file_t *cfg = cfg_from("cheats = \"2\"\ncheat0_desc = \"A\"\n"
                                 "cheat1_desc = \"B\"\n");
   config_file_t *back;
   const struct config_entry_list *e;
   char *dumped;
   size_t n = 0;

   config_set_string(cfg, "cheats",      "3");
   config_set_string(cfg, "cheat0_desc", "EDITED");
   config_set_string(cfg, "cheat2_desc", "C");

   dumped = cfg_dump_to_string(cfg, false);
   back   = cfg_from(dumped);

   for (e = back->entries; e; e = e->next)
      if (e->key)
         n++;
   if (n != 4)
   {
      printf("[FAILED] round-trip carries %u entries, expected 4 - "
            "duplicates were written:\n%s", (unsigned)n, dumped);
      abort();
   }
   if (     strcmp(config_get_entry(back, "cheats")->value,      "3")
         || strcmp(config_get_entry(back, "cheat0_desc")->value, "EDITED")
         || strcmp(config_get_entry(back, "cheat1_desc")->value, "B")
         || strcmp(config_get_entry(back, "cheat2_desc")->value, "C"))
   {
      printf("[FAILED] a value did not survive the round trip:\n%s",
            dumped);
      abort();
   }
   free(dumped);
   config_file_free(cfg);
   config_file_free(back);
   printf("[SUCCESS] setting over parsed keys replaces rather than "
         "duplicating\n");
}

/* The list is only ever appended to at conf->tail, so an inserting
 * set no longer walks to find the end.  Quadratic insert behaviour
 * would take this from milliseconds to minutes, so a generous wall
 * clock bound is enough to catch a regression without being flaky. */
static void test_config_set_insert_is_not_quadratic(void)
{
   const int n        = 40000;
   config_file_t *cfg = config_file_new_alloc();
   clock_t t0;
   double elapsed;
   int i;

   if (!cfg)
      abort();
   t0 = clock();
   for (i = 0; i < n; i++)
   {
      char key[32];
      snprintf(key, sizeof(key), "cheat%d_value", i);
      config_set_string(cfg, key, "1");
   }
   elapsed = (double)(clock() - t0) / CLOCKS_PER_SEC;
   if (elapsed > 5.0)
   {
      printf("[FAILED] %d inserts took %.2fs - the insert path is "
            "walking the list again\n", n, elapsed);
      abort();
   }
   if (!config_get_entry(cfg, "cheat0_value")
         || !config_get_entry(cfg, "cheat39999_value"))
      abort();
   config_file_free(cfg);
   printf("[SUCCESS] %d inserts in %.2fs without the no-duplicates "
         "flag\n", n, elapsed);
}

/* Setter-created entries are slab-allocated like parsed ones, so
 * they must not be free()d individually at teardown and a failed
 * insert must give its slot back.  Both are invisible in a plain
 * run and immediate under the sanitizers this suite runs with, so
 * this exercises the mix that would catch a mistake: pooled entries
 * either side of a parsed one, entries whose values are later
 * replaced and unset, and a config pilfered by append_conf. */
static void test_config_setter_entries_are_pooled(void)
{
   config_file_t *cfg = cfg_from("parsed_a = \"1\"\nparsed_b = \"2\"\n");
   config_file_t *donor;
   struct config_entry_list *entry;
   const struct config_entry_list *e;
   size_t n = 0;
   int i;

   /* Enough to cross the pool's block growth more than once. */
   for (i = 0; i < 200; i++)
   {
      char key[32];
      snprintf(key, sizeof(key), "set_%d", i);
      config_set_string(cfg, key, "v");
   }
   if (!(entry = config_get_entry(cfg, "set_0")))
      abort();
   if (!(entry->flags & CONF_ENTRY_FLG_POOLED))
   {
      printf("[FAILED] a setter-created entry is not pooled\n");
      abort();
   }
   /* Replacing a value must not disturb the entry's pooled-ness -
    * clearing it made teardown free() a pool-interior pointer. */
   config_set_string(cfg, "set_0", "replaced");
   if (!(entry->flags & CONF_ENTRY_FLG_POOLED))
   {
      printf("[FAILED] replacing a value cleared POOLED\n");
      abort();
   }
   config_unset(cfg, "set_1");
   config_set_string(cfg, "parsed_a", "overwritten");

   donor = cfg_from("donor = \"1\"\n");
   config_set_string(donor, "donor_set", "1");
   if (!config_file_append_conf(cfg, donor))
      abort();
   cfg_check_tail(cfg, "after appending a config with pooled entries");

   for (e = cfg->entries; e; e = e->next)
      if (e->key)
         n++;
   /* 2 parsed + 200 set - 1 unset + 2 donor */
   if (n != 203)
   {
      printf("[FAILED] entry count is %u, expected 203\n", (unsigned)n);
      abort();
   }
   if (     strcmp(config_get_entry(cfg, "set_0")->value, "replaced")
         || strcmp(config_get_entry(cfg, "parsed_a")->value, "overwritten")
         || !config_get_entry(cfg, "donor_set"))
      abort();
   config_file_free(cfg);
   printf("[SUCCESS] setter entries share the parser's pool and "
         "survive replace, unset and append\n");
}

/* A save can mix borrowed strings, ordinary replacements and long
 * values. Appending must transfer every block with its entries. */
static void test_config_save_strings(void)
{
   config_file_t *cfg = cfg_from("base = 1\n");
   config_file_t *donor = config_file_new_alloc();
   struct config_entry_list *entry;
   static char large[4097];
   char key[32];
   char *taken;
   unsigned i;
   unsigned borrowed = CONF_ENTRY_FLG_KEY_BORROWED | CONF_ENTRY_FLG_VAL_BORROWED;
   static const int numbers[] = { INT_MIN, -100, -1, 0, 9, 10, INT_MAX };
   for (i = 0; i < sizeof(numbers) / sizeof(numbers[0]); i++)
   {
      size_t len = snprintf(key, sizeof(key), "%d", numbers[i]);
      if (config_set_int(cfg, "number", numbers[i]) != len
            || strcmp(config_get_entry(cfg, "number")->value, key))
         abort();
   }
   if (config_set_uint(cfg, "number", UINT_MAX)
         != (size_t)snprintf(key, sizeof(key), "%u", UINT_MAX)
         || strcmp(config_get_entry(cfg, "number")->value, key))
      abort();
   donor->flags |= CONF_FILE_FLG_POOL_STRINGS;
   for (i = 0; i < 1000; i++)
   {
      snprintf(key, sizeof(key), "item_%u", i);
      config_set_uint(donor, key, i);
   }
   /* Growing a populated index must retain the borrowed keys and the
    * entries they resolve to. Smaller hints must leave it alone. */
   entry = config_get_entry(donor, "item_123");
   config_file_reserve(donor, 3000);
   config_file_reserve(donor, 16);
   if (config_get_entry(donor, "item_123") != entry)
      abort();
   if (!entry || (entry->flags & borrowed) != borrowed || entry->value_len != 3)
      abort();
   config_set_string(donor, "item_123", "new");
   config_unset(donor, "item_124");
   memset(large, 'x', sizeof(large) - 1);
   config_set_string(donor, "large", large);
   if (!config_file_append_conf(cfg, donor))
      abort();
   taken = config_take_string(cfg, "item_999");
   if (!taken || config_get_entry(cfg, "item_124")
         || strcmp(config_get_entry(cfg, "item_123")->value, "new")
         || strcmp(config_get_entry(cfg, "large")->value, large))
      abort();
   config_file_free(cfg);
   if (strcmp(taken, "999"))
      abort();
   free(taken);
   printf("[SUCCESS] pooled save strings survive replace, unset, append and take\n");
}

/* Exercise adjacent quotes across output blocks, including the
 * last byte of a value and a run followed by trailing backslashes. */
static void test_config_dump_quote_run(void)
{
   size_t n = 4096;
   char *value = (char*)malloc(n + 3);
   config_file_t *cfg = config_file_new_alloc();
   unsigned pass;
   if (!value || !cfg)
      abort();
   memset(value, '"', n);
   for (pass = 0; pass < 2; pass++)
   {
      char *text;
      size_t i;
      strcpy(value + n, pass ? "\\\\" : "");
      config_set_string(cfg, "k", value);
      text = cfg_dump_to_string(cfg, false);
      if (strncmp(text, "k = \"", 5))
         abort();
      for (i = 0; i < n; i++)
         if (text[5 + 2 * i] != '\\' || text[6 + 2 * i] != '"')
            abort();
      if (strcmp(text + 5 + 2 * n, pass ? "\\\\\\\\\"\n" : "\"\n"))
         abort();
      free(text);
   }
   config_file_free(cfg);
   free(value);
}

/* A quote found partway through a short copy must restart at the
 * value, retaining the prefix and doubling preceding backslashes. */
static void test_config_dump_short_values(void)
{
   config_file_t *cfg = config_file_new_alloc();
   char val[12];
   size_t n, pos;
   if (!cfg)
      abort();
   for (n = 6; n <= 10; n++)
      for (pos = 0; pos <= n; pos++)
      {
         char *text;
         config_file_t *parsed;
         struct config_entry_list *entry;
         memset(val, 'a', n);
         if (pos < n)
            val[pos] = '"';
         if (pos)
            val[pos - 1] = '\\';
         val[n] = '\0';
         config_set_string(cfg, "short", val);
         text = cfg_dump_to_string(cfg, false);
         parsed = config_file_new_take_string(text, strlen(text), NULL);
         if (!parsed || !(entry = config_get_entry(parsed, "short"))
               || strcmp(entry->value, val))
            abort();
         config_file_free(parsed);
      }
   config_file_free(cfg);
}

/* Exercise both sides of the short-span cutoff and an overlapping
 * move with ordinary backslashes, escaped quotes and a final run. */
static void test_config_escaped_suffix(void)
{
   /* The 10-byte line prefix and two escaped quotes leave 4082
    * bytes between the quotes for an exact 4096-byte block. */
   static const unsigned gaps[] = {
      0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 16, 4081, 4082, 4083, 4084, 4096
   };
   static const char tail[] = "\\folder\\file\"#end\\\\";
   unsigned i;
   for (i = 0; i < sizeof(gaps) / sizeof(gaps[0]); i++)
   {
      size_t gap = gaps[i];
      char *value = (char*)malloc(gap + sizeof(tail) + 2);
      config_file_t *out = config_file_new_alloc();
      config_file_t *in;
      char *text;
      struct config_entry_list *entry;
      if (!value || !out)
         abort();
      value[0] = '"';
      memset(value + 1, 'a', gap);
      value[gap + 1] = '"';
      memcpy(value + gap + 2, tail, sizeof(tail));
      config_set_string(out, "suffix", value);
      text = cfg_dump_to_string(out, false);
      config_file_free(out);
      in = config_file_new_take_string(text, strlen(text), NULL);
      if (!in || !(entry = config_get_entry(in, "suffix"))
            || strcmp(entry->value, value)
            || entry->value_len != strlen(value))
         abort();
      config_file_free(in);
      free(value);
   }
}

static void test_config_long_escaped_prefix(void)
{
   static const char prefix[] = "path = \"C:\\games\\";
   static const char suffix[] = "\\\"#name\\\"\" # trailing comment\n";
   size_t offset = sizeof(prefix) - 1 + 4096;
   size_t len = offset + sizeof(suffix) - 1;
   char *text = (char*)malloc(len + 1);
   config_file_t *cfg;
   struct config_entry_list *entry;
   size_t i;
   if (!text)
      abort();
   memcpy(text, prefix, sizeof(prefix) - 1);
   memset(text + sizeof(prefix) - 1, 'a', 4096);
   memcpy(text + offset, suffix, sizeof(suffix));
   cfg = config_file_new_take_string(text, len, NULL);
   if (!cfg || !(entry = config_get_entry(cfg, "path"))
         || entry->value != text + 8
         || strncmp(entry->value, "C:\\games\\", 9)
         || strcmp(text + offset, "\"#name\""))
      abort();
   for (i = sizeof(prefix) - 1; i < offset; i++)
      if (text[i] != 'a')
         abort();
   config_file_free(cfg);
}

/* A value with double quotes, backslashes and '#' in it is written so
 * that reading the file back gives the same value: every string over a
 * small alphabet up to five characters, written by config_file_dump
 * and read back by the parser (with a comment after the value too). */
static void test_config_quoted_values_round_trip(void)
{
   static const char alphabet[] = { 'a', '"', '\\', '#', ' ', '/' };
   enum { K = sizeof(alphabet), MAXLEN = 5 };
   char val[MAXLEN + 1];
   unsigned digits[MAXLEN];
   unsigned len, i, checked = 0;

   for (len = 0; len <= MAXLEN; len++)
   {
      memset(digits, 0, sizeof(digits));
      for (;;)
      {
         int pass;
         for (i = 0; i < len; i++)
            val[i] = alphabet[digits[i]];
         val[len] = '\0';

         for (pass = 0; pass < 2; pass++)
         {
            config_file_t *out = config_file_new_alloc();
            config_file_t *in;
            char *text, *line, *got = NULL;

            config_set_string(out, "k", val);
            text = cfg_dump_to_string(out, false);
            config_file_free(out);
            if (pass)
            {
               /* the same line with a comment after it */
               size_t n = strlen(text);
               char *t  = (char*)malloc(n + 32);
               memcpy(t, text, n);
               while (n && (t[n - 1] == '\n' || t[n - 1] == '\r'))
                  n--;
               strcpy(t + n, "  # \"note\" #\n");
               free(text);
               text = t;
            }
            line = strdup(text);
            in   = config_file_new_from_string(line, NULL);
            free(line);
            if (!in || !config_get_string(in, "k", &got)
                  || strcmp(got ? got : "", val))
            {
               printf("[FAILED] value [%s] written as [%s] read back as [%s]\n",
                     val, text, got ? got : "(none)");
               abort();
            }
            free(got);
            free(text);
            config_file_free(in);
            checked++;
         }

         for (i = 0; i < len; i++)
         {
            if (++digits[i] < K)
               break;
            digits[i] = 0;
         }
         if (i == len)
            break;
      }
   }
   printf("[SUCCESS] %u quoted values round-trip\n", checked);
}

/* Grow past multiple window boundaries, then reuse the window
 * for a second line after a split CRLF. */
static void test_stream_window_growth(void)
{
   static const char tail[] = "\nend = 1";
   static char text[sizeof("key = ") - 1 + 65536 + 1];
   static const size_t chunks[] = { 511, 4096, 8192, 10000, sizeof(text) };
   size_t i;
   size_t prefix = sizeof("key = ") - 1;
   memcpy(text, "key = ", prefix);
   memset(text + prefix, 'x', 65536);
   text[sizeof(text) - 1] = '\r';
   for (i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++)
   {
      config_file_stream_t *stream = config_file_stream_new(NULL);
      config_file_t *cfg;
      char *value;
      size_t pos = 0;
      if (!stream)
         abort();
      while (pos < sizeof(text))
      {
         size_t n = sizeof(text) - pos;
         if (n > chunks[i])
            n = chunks[i];
         if (!config_file_stream_push(stream, text + pos, n))
            abort();
         pos += n;
      }
      if (!config_file_stream_push(stream, tail, sizeof(tail) - 1))
         abort();
      cfg = config_file_stream_finish(stream);
      if (!cfg || !config_get_entry(cfg, "end"))
         abort();
      value = config_take_string(cfg, "key");
      config_file_free(cfg);
      if (!value || strlen(value) != 65536
            || memcmp(value, text + prefix, 65536))
         abort();
      free(value);
   }
}

static void test_stream_slice_boundary(void)
{
   static const size_t tails[] = { 0, 1, 127, 128, 129, 4090 };
   static char text[8192];
   size_t i;
   for (i = 0; i < sizeof(tails) / sizeof(tails[0]); i++)
   {
      size_t cut = 4096 - tails[i];
      config_file_stream_t *stream = config_file_stream_new(NULL);
      config_file_t *cfg;
      char *a, *b;
      memset(text, 'x', sizeof(text));
      memcpy(text, "a = ", 4);
      memcpy(text + cut - 1, "\nb = ", 5);
      memcpy(text + sizeof(text) - 6, "\nc = 3", 6);
      if (!stream || !config_file_stream_push(stream, text, sizeof(text)))
         abort();
      cfg = config_file_stream_finish(stream);
      if (!cfg || !config_get_entry(cfg, "c")
            || strcmp(config_get_entry(cfg, "c")->value, "3"))
         abort();
      a = config_take_string(cfg, "a");
      b = config_take_string(cfg, "b");
      config_file_free(cfg);
      if (!a || strlen(a) != cut - 5
            || !b || strlen(b) != sizeof(text) - cut - 10)
         abort();
      free(a);
      free(b);
   }
}

static void test_stream_window_regrowth(void)
{
   static char text[9000];
   config_file_stream_t *stream = config_file_stream_new(NULL);
   config_file_t *cfg;
   char *a, *b;
   memset(text, 'x', sizeof(text));
   memcpy(text, "a = ", 4);
   text[4499] = '\n';
   if (!stream || !config_file_stream_push(stream, text, 4096)
         || !config_file_stream_push(stream, text + 4096, 4500 - 4096))
      abort();

   /* Reuse the input and grow past the first completed line. */
   text[0] = 'b';
   text[4499] = 'y';
   text[8999] = '\n';
   if (!config_file_stream_push(stream, text, 8192)
         || !config_file_stream_push(stream, text + 8192, sizeof(text) - 8192))
      abort();
   cfg = config_file_stream_finish(stream);
   if (!cfg)
      abort();
   a = config_take_string(cfg, "a");
   b = config_take_string(cfg, "b");
   config_file_free(cfg);
   if (!a || strlen(a) != 4495 || !b || strlen(b) != 8995
         || memcmp(a, text + 4, 4495) || memcmp(b, text + 4, 8995))
      abort();
   free(a);
   free(b);
}

static void test_stream_final_value(void)
{
   static const size_t lengths[] = { 1025, 65535, 65536, 66000 };
   static const char prefix[] = "  last = \"";
   static const char suffix[] = "\" # comment";
   static char text[66000];
   size_t i;
   memset(text, 'x', sizeof(text));
   for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++)
   {
      config_file_stream_t *stream = config_file_stream_new(NULL);
      config_file_t *cfg;
      struct config_entry_list *entry;
      char *value;
      if (!stream || (i == 0 && !config_file_stream_push(stream, "last = 1\n", 9))
            || !config_file_stream_push(stream, prefix, sizeof(prefix) - 1)
            || !config_file_stream_push(stream, text, lengths[i])
            || !config_file_stream_push(stream, suffix, sizeof(suffix) - 1))
         abort();
      cfg = config_file_stream_finish(stream);
      if (!cfg || !(entry = config_get_entry(cfg, "last")))
         abort();
      if (!i)
      {
         if (strcmp(entry->value, "1") || cfg->tail == entry
               || strlen(cfg->tail->value) != lengths[i])
            abort();
         config_file_free(cfg);
         continue;
      }
      value = entry->value;
      if (config_take_string(cfg, "last") != value)
         abort();
      config_file_free(cfg);
      if (!value || strlen(value) != lengths[i] || memcmp(value, text, lengths[i]))
         abort();
      free(value);
   }
}

static void test_stream_split_line(void)
{
   static const size_t prefixes[] = { 512, 1023, 1024, 1025 };
   static char text[4102];
   size_t i;
   for (i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
   {
      size_t split = prefixes[i];
      size_t end = 1023 + i;
      config_file_stream_t *stream = config_file_stream_new(NULL);
      config_file_t *cfg;
      char *a, *b;
      memset(text, 'x', sizeof(text));
      memcpy(text, "a = ", 4);
      memcpy(text + end, "\nb = ", 5);
      memcpy(text + 4096, "\nc = 3", 6);
      if (!stream || !config_file_stream_push(stream, text, split)
            || !config_file_stream_push(stream, text + split,
               sizeof(text) - split))
         abort();
      cfg = config_file_stream_finish(stream);
      if (!cfg || !config_get_entry(cfg, "c"))
         abort();
      a = config_take_string(cfg, "a");
      b = config_take_string(cfg, "b");
      config_file_free(cfg);
      if (!a || strlen(a) != end - 4 || !b || strlen(b) != 4096 - end - 5)
         abort();
      free(a);
      free(b);
   }
}

static void test_stream_ignored_packets(void)
{
   static const char prefix[] = { '#', 'i', '\n' };
   static const char mixed[] = "# comment\nkey = value\n";
   static const char reference[] = "\n#reference \"base.cfg\"\n";
   config_file_stream_t *stream = config_file_stream_new(NULL);
   config_file_t *cfg;
   struct config_entry_list *entry;
   /* The packet need not be NUL-terminated. A truncated directive
    * and lines without assignments should not start an entry pool. */
   if (!stream || !config_file_stream_push(stream, prefix, sizeof(prefix))
         || !config_file_stream_push(stream, "# a = b\n", 8)
         || !config_file_stream_push(stream, "ignored\n\n", 9))
      abort();
   cfg = config_file_stream_finish(stream);
   if (!cfg || cfg->entry_pool || cfg->entries || cfg->owned_bufs)
      abort();
   config_file_free(cfg);

   /* A later line may still be a directive or a setting. */
   stream = config_file_stream_new(NULL);
   if (!stream || !config_file_stream_push(stream, reference, sizeof(reference) - 1)
         || !config_file_stream_push(stream, mixed, sizeof(mixed) - 1))
      abort();
   cfg = config_file_stream_finish(stream);
   if (!cfg || !cfg->references || strcmp(config_file_next_reference(cfg, NULL), "base.cfg")
         || !(entry = config_get_entry(cfg, "key"))
         || strcmp(entry->value, "value"))
      abort();
   config_file_free(cfg);
}

static void test_stream_small_batches(void)
{
   char text[256];
   config_file_stream_t *stream = config_file_stream_new(NULL);
   config_file_t *cfg;
   char *value;
   struct config_entry_list *entry;
   /* Reuse the same input for two complete batches, then split a
    * key across the transition to a persistent window. */
   memset(text, 'x', sizeof(text));
   memcpy(text, "a = ", 4);
   text[254] = '\n';
   if (!stream || !config_file_stream_push(stream, text, 255))
      abort();
   /* An ignored packet can reuse the same pool scratch space. */
   if (!config_file_stream_push(stream, "ignored\n\n", 9))
      abort();
   memcpy(text, "b = 2\n", 6);
   if (!config_file_stream_push(stream, text, 6)
         || !config_file_stream_push(stream, "thi", 3))
      abort();
   memset(text, '\n', sizeof(text));
   memcpy(text, "rd = 3\n", 7);
   if (!config_file_stream_push(stream, text, sizeof(text)))
      abort();
   cfg = config_file_stream_finish(stream);
   if (!cfg || cfg->entries_map->count != 3
         || !(entry = config_get_entry(cfg, "b"))
         || strcmp(entry->value, "2")
         || !(entry = config_get_entry(cfg, "third"))
         || strcmp(entry->value, "3"))
      abort();
   value = config_take_string(cfg, "a");
   config_file_free(cfg);
   if (!value || strlen(value) != 250 || strspn(value, "x") != 250)
      abort();
   free(value);
}

static void test_stream_full_string_block(void)
{
   char text[255];
   config_file_stream_t *stream = config_file_stream_new(NULL);
   config_file_t *cfg;
   struct config_entry_list *entry;
   char *taken;
   /* The first packet fits alongside its strings. The second can
    * use spare entry slots. All values must fit one string block. */
   memset(text, 'x', sizeof(text));
   memcpy(text, "a = ", 4);
   text[254] = '\n';
   if (!stream || !config_file_stream_push(stream, text, sizeof(text)))
      abort();
   text[0] = 'b';
   text[4] = 'y';
   if (!config_file_stream_push(stream, text, sizeof(text))
         || !config_file_stream_push(stream, "c = 3\n", 6))
      abort();
   memset(text, 0, sizeof(text));
   cfg = config_file_stream_finish(stream);
   if (!cfg || !cfg->owned_bufs || cfg->owned_bufs->next
         || !(entry = config_get_entry(cfg, "a"))
         || strspn(entry->value, "x") != 250
         || !(entry = config_get_entry(cfg, "c"))
         || strcmp(entry->value, "3"))
      abort();
   taken = config_take_string(cfg, "b");
   config_file_free(cfg);
   if (!taken || taken[0] != 'y' || strspn(taken + 1, "x") != 249)
      abort();
   free(taken);
}

static void test_stream_entry_scratch(void)
{
   char text[255];
   config_file_stream_t *stream = config_file_stream_new(NULL);
   config_file_t *cfg;
   struct config_entry_list *entry;
   char *taken;
   unsigned i;
   /* Fill seven entry slots, leaving one for the next key and
    * eight for its input. On 32-bit hosts the window may be used. */
   memset(text, 'x', sizeof(text));
   memcpy(text, "a = ", 4);
   text[39] = '\n';
   for (i = 0; i < 7; i++)
   {
      text[0] = (char)('a' + i);
      if (!stream || !config_file_stream_push(stream, text, 40))
         abort();
   }
   text[0] = 'h';
   text[39] = 'x';
   text[254] = '\n';
   if (!config_file_stream_push(stream, text, sizeof(text)))
      abort();
   /* Reuse every scratch slot, then grow the entry pool. */
   for (i = 8; i < 17; i++)
   {
      text[0] = (char)('a' + i);
      text[5] = '\n';
      if (!config_file_stream_push(stream, text, 6))
         abort();
   }
   cfg = config_file_stream_finish(stream);
   if (!cfg || cfg->entries_map->count != 17
         || !(entry = config_get_entry(cfg, "q"))
         || strcmp(entry->value, "x"))
      abort();
   taken = config_take_string(cfg, "h");
   config_file_free(cfg);
   if (!taken || strlen(taken) != 250 || strspn(taken, "x") != 250)
      abort();
   free(taken);
}

static void test_stream_batch_regrowth(void)
{
   static char text[1900];
   config_file_stream_t *stream = config_file_stream_new(NULL);
   config_file_t *cfg;
   char *value;
   /* Start with a complete batch and retain part of the next key
    * across the resize. The second batch still fits in 2 KiB. */
   memset(text, '\n', sizeof(text));
   memcpy(text, "a = 1\n", 6);
   memcpy(text + 1200, "sec", 3);
   if (!stream || !config_file_stream_push(stream, text, 1203))
      abort();
   memcpy(text, "ond = 2\n", 8);
   memset(text + 8, '\n', sizeof(text) - 8);
   if (!config_file_stream_push(stream, text, sizeof(text)))
      abort();
   cfg = config_file_stream_finish(stream);
   if (!cfg || !config_get_entry(cfg, "a"))
      abort();
   value = config_take_string(cfg, "second");
   config_file_free(cfg);
   if (!value || strcmp(value, "2"))
      abort();
   free(value);
}

static void test_stream_repeated_batch(void)
{
   static char text[48 * 40];
   size_t len = 0;
   unsigned i;
   config_file_stream_t *stream = config_file_stream_new(NULL);
   config_file_t *cfg;
   struct config_entry_list *entry;
   /* The second batch looks dense but contains only overrides. */
   for (i = 0; i < 48; i++)
      len += snprintf(text + len, 40, "controller_key_%03u = value_%03u\n", i, i);
   if (!stream || !config_file_stream_push(stream, text, len))
      abort();
   memcpy(strstr(text, "value_000"), "value_new", 9);
   if (!config_file_stream_push(stream, text, len))
      abort();
   cfg = config_file_stream_finish(stream);
   if (!cfg || cfg->entries_map->count != 48
         || cfg->entries_map->capacity != 128
         || !(entry = config_get_entry(cfg, "controller_key_000"))
         || strcmp(entry->value, "value_000"))
      abort();
   config_file_free(cfg);
}

static void test_stream_string_reservation(void)
{
   static char text[64 * 32];
   unsigned i;
   size_t len = 0;
   config_file_stream_t *stream = config_file_stream_new(NULL);
   config_file_t *cfg;
   char *taken;
   for (i = 0; i < 64; i++)
      len += snprintf(text + len, 32, "setting_%03u = value_%03u\n", i, i);
   /* Complete the first line across pushes. The entire batch should
    * fit one string block and outlive both the input and window. */
   if (!stream || !config_file_stream_push(stream, text, 7)
         || !config_file_stream_push(stream, text + 7, len - 7))
      abort();
   memset(text, 0, sizeof(text));
   cfg = config_file_stream_finish(stream);
   if (!cfg || !cfg->owned_bufs || cfg->owned_bufs->next
         || cfg->entries_map->count != 64)
      abort();
   taken = config_take_string(cfg, "setting_063");
   config_file_free(cfg);
   if (!taken || strcmp(taken, "value_063"))
      abort();
   free(taken);
}

static void test_stream_large_packet(void)
{
   static char text[32768];
   config_file_stream_t *st = config_file_stream_new(NULL);
   config_file_t *conf;
   char *value;
   size_t i;
   memset(text, 'x', sizeof(text));
   memcpy(text, "a = 1\nb = ", 10);
   memcpy(text + 16383, "\nc = 3\nd = 4", 12);
   text[16395] = '\0';
   if (!st || !config_file_stream_push(st, text, sizeof(text)))
      abort();
   conf = config_file_stream_finish(st);
   if (!conf || !(value = config_take_string(conf, "b"))
         || strlen(value) != 16373)
      abort();
   for (i = 0; i < 16373; i++)
      if (value[i] != 'x')
         abort();
   free(value);
   value = config_take_string(conf, "d");
   if (!value || strcmp(value, "4"))
      abort();
   free(value);
   config_file_free(conf);
}

/* Compare the word scan with the scalar final-line path. Vary
 * alignment and place a delimiter in every byte of the second word.
 * Missing a delimiter would make the trailing "more" part of a key. */
static void test_config_key_scan(void)
{
   static const unsigned char stops[] = { 1, 9, 13, 32, 127, 128, 255 };
   char text[64];
   size_t i, j;
   for (i = 0; i < sizeof(size_t); i++)
   {
      size_t len = sizeof(size_t) + i;
      char *key = text + i;
      memset(text, ' ', i);
      memset(key, '!', len);
      key[len - 1] = '~';
      for (j = 0; j < sizeof(stops); j++)
      {
         config_file_t *cfg;
         key[len] = (char)stops[j];
         strcpy(key + len + 1, "more = rejected\n");
         cfg = cfg_from(text);
         if (!cfg || cfg->entries)
            abort();
         config_file_free(cfg);
      }
      for (j = 0; j < 2; j++)
      {
         config_file_t *cfg;
         strcpy(key + len, j ? " = accepted\n" : " = accepted");
         cfg = cfg_from(text);
         key[len] = '\0';
         if (!cfg || !config_get_entry(cfg, key))
            abort();
         config_file_free(cfg);
      }
   }
}

static void test_config_value_scan(void)
{
   static const unsigned char stops[] = { 1, 9, 13, 32, '#', 127, 128, 255 };
   char text[96];
   size_t i, j;
   /* End on and around a word boundary with and without a final
    * newline. cfg_from duplicates exactly the supplied string. */
   for (i = 0; i <= 3 * sizeof(size_t); i++)
   {
      memcpy(text, "k = ", 4);
      memset(text + 4, 'x', i);
      for (j = 0; j < 2; j++)
      {
         config_file_t *cfg;
         struct config_entry_list *entry;
         strcpy(text + 4 + i, j ? "\n" : "");
         cfg = cfg_from(text);
         entry = config_get_entry(cfg, "k");
         if (!entry || !entry->value || strlen(entry->value) != i
               || memcmp(entry->value, text + 4, i))
            abort();
         config_file_free(cfg);
      }
   }
   /* Exercise each delimiter position in a mixed word, including
    * a comment stripped to NUL before the newline boundary. */
   for (i = 1; i < 3 * sizeof(size_t); i++)
   {
      char *value = text + i + 4;
      for (j = 0; j < sizeof(stops); j++)
      {
         config_file_t *cfg;
         struct config_entry_list *entry;
         memset(text, ' ', i);
         memcpy(text + i, "k = ", 4);
         memset(value, '~', i);
         value[i] = (char)stops[j];
         strcpy(value + i + 1, "trailing text\n");
         cfg = cfg_from(text);
         if (!cfg || !(entry = config_get_entry(cfg, "k")) || !entry->value)
            abort();
         if (strlen(entry->value) != i || memcmp(entry->value, value, i))
            abort();
         config_file_free(cfg);
      }
   }
}

static void test_config_file_comment_blocks(void)
{
   /* Fill the initial entry block, then end with comments. */
   char text[] =
      "a = 1\nb = 2\nc = 3\nd = 4\ne = 5\nf = 6\ng = 7\nh = 8\n"
      "i = 9\nj = 10\nk = 11\nl = 12\nm = 13\nn = 14\no = 15\np = 16\n"
      "# trailing comment\r\n\r\n# no final newline";
   char mixed[] = "\n\r\n#i\n#r\n#\n\rkey = 1\n#";
   static const char skipped[] = "\0\r\0\0i\0\0r\0\0\0";
   char directives[] =
      "a = 1\n# first\n\n# second\r\n#reference \"base.cfg\"\n"
      "# third\nb = \"in#side\" # trailing\n";
   config_file_t *cfg = config_file_new_from_string(text, NULL);
   if (!cfg || !cfg->entry_pool || cfg->entry_pool->next
         || cfg->entry_pool->used != 16 || !config_get_entry(cfg, "p"))
      abort();
   config_file_free(cfg);

   /* Preserve the in-place terminators for LF and CRLF. A lone
    * carriage return before a key is whitespace on the same line. */
   cfg = config_file_new_from_string(mixed, NULL);
   if (!cfg || !config_get_entry(cfg, "key")
         || memcmp(mixed, skipped, sizeof(skipped) - 1)
         || mixed[sizeof(mixed) - 2] != '\0')
      abort();
   config_file_free(cfg);

   cfg = config_file_new_from_string(directives, NULL);
   if (!cfg || !cfg->references || strcmp(config_file_next_reference(cfg, NULL), "base.cfg")
         || !config_get_entry(cfg, "b")
         || strcmp(config_get_entry(cfg, "b")->value, "in#side"))
      abort();
   config_file_free(cfg);
}

static void test_config_unbound_input(void)
{
   static const char text[] =
      "a = \"nul\"\nb = \"null\"\nc = \"nul\" # comment\r\nd = \"nul\"";
   char *buf = strdup(text);
   config_file_t *cfg;
   struct config_entry_list *entry;
   char *taken;
   if (!buf)
      abort();
   cfg = config_file_new_take_string(buf, sizeof(text) - 1, NULL);
   if (!cfg || !(entry = config_get_entry(cfg, "a"))
         || entry->value != buf + 5 || strcmp(entry->value, "nul")
         || !(entry = config_get_entry(cfg, "b"))
         || strcmp(entry->value, "null")
         || !(entry = config_get_entry(cfg, "d"))
         || strcmp(entry->value, "nul"))
      abort();
   taken = config_take_string(cfg, "c");
   config_file_free(cfg);
   if (!taken || strcmp(taken, "nul"))
      abort();
   free(taken);
}

static void test_config_file_pool_growth(void)
{
   static const char comments[] = "#ignored\r\n\r\n#random\n";
   static const char directive[] = "# header\n#reference \"some/other.cfg\"\nk = 1\n";
   config_file_t *cfg = config_file_new_take_string(
         strdup(comments), sizeof(comments) - 1, NULL);
   unsigned pass;
   if (!cfg || cfg->entry_pool || cfg->entries)
      abort();
   config_file_free(cfg);

   cfg = config_file_new_take_string(strdup(directive),
         sizeof(directive) - 1, NULL);
   if (!cfg || !cfg->references || !config_get_entry(cfg, "k"))
      abort();
   config_file_free(cfg);

   /* A short tail should not require another full block. An
    * understated length must never truncate the parsed input. */
   for (pass = 0; pass < 2; pass++)
   {
      struct config_file_entry_pool *blk;
      char *text = (char*)malloc(1025 * 32);
      size_t len = 0;
      size_t cap = 0;
      size_t used = 0;
      unsigned i;
      if (!text)
         abort();
      for (i = 0; i < 1025; i++)
         len += snprintf(text + len, 32, "k%04u = 1\n", i);
      /* The only comment marker is beyond the length hint.
       * Keep the other pass entirely free of comment markers. */
      if (pass)
         strcpy(text + len - 1, "#ignored");
      cfg = config_file_new_take_string(text, pass ? 1 : len, NULL);
      if (!cfg || !config_get_entry(cfg, "k1024")
            || strcmp(config_get_entry(cfg, "k1024")->value, "1"))
         abort();
      for (blk = cfg->entry_pool; blk; blk = blk->next)
      {
         cap  += blk->cap;
         used += blk->used;
      }
      if (used != 1025 || (!pass && cap > 1100))
         abort();
      config_file_free(cfg);
   }
}

static void test_config_file_annotated_hint(void)
{
   static const char comments[] =
      "# comment text\n# comment text\n# comment text\n# comment text\n";
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned i;
      size_t len = 0;
      char *text = (char*)malloc(128 * 80);
      config_file_t *cfg;
      if (!text)
         abort();
      for (i = 0; i < 128; i++)
      {
         len += snprintf(text + len, 20, "k%u = 1\n", i);
         if (!pass || i < 64)
         {
            memcpy(text + len, comments, sizeof(comments));
            len += sizeof(comments) - 1;
         }
      }
      cfg = config_file_new_take_string(text, len, NULL);
      /* A regular sample should fit in one modest block. When
       * comments stop early the pool and map must grow normally. */
      if (!cfg || !cfg->entry_pool || cfg->entries_map->count != 128
            || !config_get_entry(cfg, "k127")
            || (!pass && (cfg->entry_pool->next || cfg->entry_pool->cap > 192
                  || cfg->entries_map->capacity > 512)))
         abort();
      config_file_free(cfg);
   }
}

static void test_config_file_dense_suffix(void)
{
   static const char comments[] =
      "# comment text\n# comment text\n# comment text\n# comment text\n";
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned i;
      size_t len = 0;
      char *text = (char*)malloc(1024 * 11 + 64 * sizeof(comments));
      config_file_t *cfg;
      if (!text)
         abort();
      for (i = 0; i < 1024; i++)
      {
         len += snprintf(text + len, 11, "k%04u = 1\n", i);
         if (i < 64)
         {
            memcpy(text + len, comments, sizeof(comments));
            len += sizeof(comments) - 1;
         }
      }
      /* The second hint points beyond the allocation. Only the
       * actual string can establish where the suffix begins. */
      cfg = config_file_new_take_string(text, pass ? len * 2 : len, NULL);
      if (!cfg || !cfg->entry_pool
            || (cfg->entry_pool->next && cfg->entry_pool->next->next)
            || cfg->entries_map->capacity > 2048
            || cfg->entries_map->count != 1024
            || !config_get_entry(cfg, "k1023"))
         abort();
      config_file_free(cfg);
   }
}

static void test_config_file_sparse_hint(void)
{
   static const char header[] =
      "a = 1\nb = 2\nc = 3\nd = 4\ne = 5\nf = 6\ng = 7\nh = 8\nlarge = ";
   size_t prefix = sizeof(header) - 1;
   size_t len = prefix + 65536;
   char *text = (char*)malloc(len + 1);
   config_file_t *cfg;
   struct config_entry_list *entry;
   if (!text)
      abort();
   memcpy(text, header, prefix);
   memset(text + prefix, 'x', len - prefix);
   text[len] = '\0';
   cfg = config_file_new_take_string(text, len, NULL);
   if (!cfg || !cfg->entry_pool || cfg->entry_pool->cap > 32
         || !(entry = config_get_entry(cfg, "large"))
         || entry->value != text + prefix || strlen(entry->value) != 65536)
      abort();
   config_file_free(cfg);

   /* Even a 1 KiB buffer can be almost entirely one value. */
   text = (char*)malloc(1025);
   if (!text)
      abort();
   memcpy(text, "key = ", 6);
   memset(text + 6, 'x', 1018);
   text[1024] = '\0';
   cfg = config_file_new_take_string(text, 1024, NULL);
   if (!cfg || !cfg->entry_pool || cfg->entry_pool->cap > 16
         || cfg->entries_map->capacity > 32
         || !(entry = config_get_entry(cfg, "key"))
         || entry->value != text + 6 || strlen(entry->value) != 1018)
      abort();
   config_file_free(cfg);

   cfg = config_file_new_take_string(strdup(header), len, NULL);
   if (!cfg || !config_get_entry(cfg, "h") || cfg->entry_pool->cap > 32)
      abort();
   config_file_free(cfg);
}

static void test_config_string_block_tail(void)
{
   /* Fill the first 512 bytes exactly. The second block must also
    * fit the terminator missing from the last line of input. */
   char text[513 + sizeof("b =2\nc =3")];
   config_file_t *cfg;
   char *taken;
   memcpy(text, "a =", 3);
   memset(text + 3, 'x', 509);
   memcpy(text + 512, "\nb =2\nc =3", sizeof("\nb =2\nc =3"));
   cfg = config_file_new_from_string(text, NULL);
   memset(text, 0, sizeof(text));
   if (!cfg || !cfg->owned_bufs || !cfg->owned_bufs->next
         || cfg->owned_bufs->next->next
         || !config_get_entry(cfg, "b")
         || strcmp(config_get_entry(cfg, "b")->value, "2"))
      abort();
   taken = config_take_string(cfg, "c");
   config_file_free(cfg);
   if (!taken || strcmp(taken, "3"))
      abort();
   free(taken);
}

static void test_config_copied_suffix(void)
{
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      bool repeated = (pass & 1) != 0;
      static char text[256 * 32];
      size_t len = 0;
      unsigned i;
      config_file_t *cfg;
      char *taken;
      /* Fill the first string block with distinct keys. The rest
       * either keeps growing the map or repeats the first key. */
      for (i = 0; i < 256; i++)
         len += snprintf(text + len, 32, "setting_%03u = value_%03u\n",
               repeated && i >= 32 ? 0u : i, i);
      if (pass >= 2)
      {
         config_file_stream_t *stream = config_file_stream_new(NULL);
         if (!stream || !config_file_stream_push(stream, text, 7)
               || !config_file_stream_push(stream, text + 7, len - 7))
            abort();
         cfg = config_file_stream_finish(stream);
      }
      else
         cfg = config_file_new_from_string(text, NULL);
      memset(text, 0, sizeof(text));
      if (!cfg || cfg->entries_map->count != (repeated ? 32 : 256)
            || cfg->entries_map->capacity > (repeated ? 64 : 512)
            || !cfg->tail || strcmp(cfg->tail->value, "value_255"))
         abort();
      taken = config_take_string(cfg, repeated ? "setting_000" : "setting_255");
      config_file_free(cfg);
      if (!taken || strcmp(taken, repeated ? "value_000" : "value_255"))
         abort();
      free(taken);
   }
}

static void test_config_string_block_capacity(void)
{
   enum { value_len = 1024, line_len = 4 + value_len + 1 };
   static char text[4 * line_len + 1];
   unsigned mode;
   for (mode = 0; mode < 2; mode++)
   {
      config_file_stream_t *stream = mode ? config_file_stream_new(NULL) : NULL;
      config_file_t *cfg;
      char *taken;
      unsigned i;
      if (mode && !stream)
         abort();
      for (i = 0; i < 4; i++)
      {
         char *line = text + i * line_len;
         memcpy(line, "a = ", 4);
         line[0] = (char)('a' + i);
         memset(line + 4, 'a' + i, value_len);
         line[line_len - 1] = '\n';
         if (stream && !config_file_stream_push(stream, line, line_len))
            abort();
      }
      text[sizeof(text) - 1] = '\0';
      cfg = stream ? config_file_stream_finish(stream)
                   : config_file_new_from_string(text, NULL);
      memset(text, 0, sizeof(text));
      if (!cfg || !cfg->owned_bufs || cfg->owned_bufs->next)
         abort();
      taken = config_take_string(cfg, "d");
      config_file_free(cfg);
      if (!taken || strlen(taken) != value_len)
         abort();
      for (i = 0; i < value_len; i++)
         if (taken[i] != 'd')
            abort();
      free(taken);
   }
}

static void test_pooled_parse(void)
{
   unsigned mode;
   for (mode = 0; mode < 2; mode++)
   {
      char text[] = "key = first\nkey = second\nempty = \"\"\n"
            "one = x\ntwo = yz\nthree = \"a#b\"\nfour = 1234";
      config_file_t *parent = cfg_from("other = 1\n");
      config_file_t *child;
      char *taken;
      if (mode)
      {
         config_file_stream_t *stream = config_file_stream_new(NULL);
         if (!stream || !config_file_stream_push(stream, text, 12)
               || !config_file_stream_push(stream, text + 12, sizeof(text) - 13))
            abort();
         child = config_file_stream_finish(stream);
      }
      else
         child = config_file_new_from_string(text, NULL);
      memset(text, 0, sizeof(text));
      if (!child || !child->owned_bufs || child->owned_bufs->data
            || !config_file_append_conf(parent, child))
         abort();
      {
         static const char *names[] = { "one", "two", "three", "four" };
         static const char *values[] = { "x", "yz", "a#b", "1234" };
         unsigned i;
         for (i = 0; i < 4; i++)
         {
            struct config_entry_list *entry = config_get_entry(parent, names[i]);
            if (!entry || !entry->value || entry->value_len != i + 1
                  || strcmp(entry->value, values[i]))
               abort();
         }
      }
      taken = config_take_string(parent, "key");
      if (!config_get_entry(parent, "empty")
            || *config_get_entry(parent, "empty")->value)
         abort();
      config_file_free(parent);
      if (!taken || strcmp(taken, "first"))
         abort();
      free(taken);
   }
}

int main(void)
{
   test_config_file_parse_contains("foo = \"bar\"\n",   "foo", "bar");
   test_config_file_parse_contains("foo = \"bar\"",     "foo", "bar");
   test_config_file_parse_contains("foo = \"bar\"\r\n", "foo", "bar");
   test_config_file_parse_contains("foo = \"bar\"",     "foo", "bar");

   test_config_file_parse_contains("foo = \"\"\n",   "foo", "");
   test_config_file_parse_contains("foo = \"\"",     "foo", "");
   test_config_file_parse_contains("foo = \"\"\r\n", "foo", "");
   test_config_file_parse_contains("foo = \"\"",     "foo", "");

   test_config_file_parse_contains("foo = \"\"\n",   "bar", NULL);
   test_config_file_parse_contains("foo = \"\"",     "bar", NULL);
   test_config_file_parse_contains("foo = \"\"\r\n", "bar", NULL);
   test_config_file_parse_contains("foo = \"\"",     "bar", NULL);

   test_config_file_short_comments();

   /* Non-numeric input -- must all be rejected. */
   test_config_get_int_rejects("abc");
   test_config_get_int_rejects("");
   test_config_get_int_rejects(".");
   test_config_get_int_rejects("-");
   test_config_get_int_rejects("42abc");     /* trailing garbage */
   test_config_get_int_rejects("42 extra");  /* trailing text after space */

   /* config_get_hex accepts [0-9a-fA-F] -- use characters outside it. */
   test_config_get_hex_rejects("xyz");
   test_config_get_hex_rejects("");
   test_config_get_hex_rejects("g");
   test_config_get_hex_rejects("deadbeefz");  /* trailing non-hex */
   test_config_get_hex_rejects("42 extra");   /* trailing text */

   /* Positive cases -- must still accept normal integers. */
   test_config_get_int_accepts("0",      0);
   test_config_get_int_accepts("42",     42);
   test_config_get_int_accepts("-17",   -17);
   test_config_get_int_accepts("0x10",   16);  /* hex via base-0 detection */
   test_config_get_int_accepts("010",     8);  /* octal  via base-0 detection */

   test_config_file_deinitialize_clears_fields();
   test_config_file_high_bit_bytes_smoke();
   test_config_key_scan();
   test_config_value_scan();
   test_config_map_removal();
   test_config_duplicate_at_capacity();
   test_config_lookup_collision();
   test_config_file_hash_map_agreement();
   test_config_file_stream_matches_from_string();
   test_config_file_stream_nul_ends_stream();
   test_config_file_pathless_reference_no_crash();
   test_config_file_stream_reference();
   test_config_file_long_reference_kept();
   test_config_file_borrowed_entry_lifecycle();
   test_config_file_take_string();
   test_config_userdata_arrays();
   test_config_prefixed_getters();
   test_config_single_digit_getters();
   test_config_decimal_getters();
   test_config_array_copy();
   test_config_take_string();
   test_config_entry_cached_lengths();
   test_config_file_per_config_io();
   test_config_file_append_conf_tail_matrix();
   test_config_merge_maps();
   test_config_get_config_path_pathless();
   test_stream_window_growth();
   test_stream_window_regrowth();
   test_stream_final_value();
   test_stream_slice_boundary();
   test_stream_split_line();
   test_stream_ignored_packets();
   test_stream_small_batches();
   test_stream_full_string_block();
   test_stream_entry_scratch();
   test_stream_batch_regrowth();
   test_stream_repeated_batch();
   test_stream_string_reservation();
   test_stream_large_packet();
   test_config_file_comment_blocks();
   test_config_unbound_input();
   test_config_file_pool_growth();
   test_config_file_annotated_hint();
   test_config_file_dense_suffix();
   test_config_file_sparse_hint();
   test_config_string_block_tail();
   test_config_copied_suffix();
   test_config_string_block_capacity();
   test_pooled_parse();
   test_config_file_dump_after_take_string();
   test_config_scalar_setters();
   test_config_set_string_overwrite();
   test_config_file_dump_sort_is_side_effect_free();
   test_config_set_string_on_readonly_entry();
   test_config_file_dump_runs();
   test_config_file_separated_runs();
   test_config_file_dump_sort_fallback();
   test_config_tail_is_single_authority();
   test_config_include_storage();
   test_config_include_batches();
   test_config_include_order_preserved();
   test_config_set_over_parsed_keys_round_trips();
   test_config_set_insert_is_not_quadratic();
   test_config_setter_entries_are_pooled();
   test_config_save_strings();

   /* Escaped quotes inside a value; other backslashes are kept */
   test_config_file_parse_contains(
         "k = \"it's a \\\"secret\\\".\"\n", "k", "it's a \"secret\".");
   test_config_file_parse_contains(
         "k = \"C:\\Games\\ROMs\"\n", "k", "C:\\Games\\ROMs");
   test_config_file_parse_contains(
         "k = \"C:\\Games\\\\\"\n", "k", "C:\\Games\\");
   test_config_file_parse_contains(
         "k = \"a \\\"#b\\\"\" # c\n", "k", "a \"#b\"");
   /* Written before values were escaped: a directory ending in a
    * backslash keeps it, with a comment after it or not */
   test_config_file_parse_contains(
         "k = \"C:\\Games\\\"\n", "k", "C:\\Games\\");
   test_config_file_parse_contains(
         "k = \"C:\\Games\\\" # c\n", "k", "C:\\Games\\");
   test_config_file_parse_contains(
         "k = \"\\\\server\\share\"\n", "k", "\\\\server\\share");
   test_config_dump_quote_run();
   test_config_dump_short_values();
   test_config_escaped_suffix();
   /* A hash on either side of adjacent escaped quotes stays literal.
    * With no unescaped close, the first quote ends a legacy path. */
   test_config_file_parse_contains("k = \"a\\\"\\\"#b\" # tail\n", "k", "a\"\"#b");
   test_config_file_parse_contains("k = \"a#\\\"\\\"b\" # tail", "k", "a#\"\"b");
   test_config_file_parse_contains("k = \"a\\\"\\\"#tail\n", "k", "a\\");
   test_config_file_parse_contains("k = \"a#\\\"\\\"", "k", "a#\\");
   test_config_long_escaped_prefix();
   test_config_quoted_values_round_trip();
}
