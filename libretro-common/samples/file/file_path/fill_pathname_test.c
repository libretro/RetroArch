/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (fill_pathname_test.c).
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

/* Regression for the fill_pathname() out-of-bounds write observed in
 * production iOS crash reports as
 *   __chk_fail_overflow -> __strlcpy_chk -> fill_pathname
 *      -> database_info_list_iterate_found_match (task_database.c)
 *
 * fill_pathname() is:
 *
 *     size_t _len = strlcpy(s, in_path, len);
 *     if ((tok = strrchr(path_basename(s), '.'))) { *tok = '\0'; _len = tok - s; }
 *     _len += strlcpy(s + _len, replace, len - _len);
 *
 * strlcpy() returns strlen(in_path), not the number of bytes written.
 * If strlen(in_path) >= len AND the truncated copy contains no '.' in
 * its basename, the conditional does not fire and _len stays at the
 * (large) source length.  The second strlcpy then runs as
 *   strlcpy(s + _len, replace, len - _len)
 * with len - _len underflowed to a huge size_t.  s + _len is well past
 * the end of the destination buffer, and strlcpy happily writes
 * strlen(replace) + 1 bytes there.
 *
 * On Apple platforms strlcpy is a libc symbol covered by FORTIFY, so
 * __strlcpy_chk catches the bogus length and aborts (this is the
 * SIGTRAP visible in the crash logs).  On Linux there is no FORTIFY
 * for strlcpy, so we detect the overrun by surrounding the destination
 * with sentinel bytes and checking they survive the call.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <file/file_path.h>

static int failures = 0;

#define DST_LEN     64
#define GUARD_LEN   256
#define SENTINEL    0xCC

/* Long input with no '.' anywhere -- forces fill_pathname() to take
 * the "no extension to strip" branch with _len > len. */
static void test_overlong_input_no_dot(void)
{
   char *region;
   char *dst;
   size_t i;
   size_t in_len = DST_LEN * 4;   /* 256 chars, well past DST_LEN */
   char *in_path;

   region = (char*)malloc(DST_LEN + GUARD_LEN);
   if (!region)
      abort();
   memset(region, SENTINEL, DST_LEN + GUARD_LEN);
   dst = region;

   in_path = (char*)malloc(in_len + 1);
   if (!in_path)
      abort();
   for (i = 0; i < in_len; i++)
      in_path[i] = 'a';
   in_path[in_len] = '\0';

   fill_pathname(dst, in_path, ".lpl", DST_LEN);

   /* The destination's first DST_LEN bytes are fair game for the
    * function to write into.  Anything in [DST_LEN, DST_LEN+GUARD_LEN)
    * must be untouched. */
   for (i = DST_LEN; i < (size_t)(DST_LEN + GUARD_LEN); i++)
   {
      if ((unsigned char)region[i] != SENTINEL)
      {
         printf("[FAILED] fill_pathname overran dst: byte %zu changed from 0x%02x to 0x%02x\n",
               i, SENTINEL, (unsigned char)region[i]);
         failures++;
         break;
      }
   }
   if (i == (size_t)(DST_LEN + GUARD_LEN))
      printf("[SUCCESS] overlong no-dot input did not overrun destination\n");

   free(in_path);
   free(region);
}

/* Long input where the truncated copy DOES contain a '.' -- the
 * conditional resets _len so this path was never broken, but include
 * it as a regression so a future "fix" doesn't silently break the
 * normal extension-replacement case. */
static void test_overlong_input_with_dot(void)
{
   char dst[DST_LEN];
   /* "aaaa.aaaa..." for in_len bytes -- truncation will still leave
    * dots inside the destination. */
   size_t in_len = DST_LEN * 4;
   char *in_path = (char*)malloc(in_len + 1);
   size_t i;

   if (!in_path)
      abort();
   for (i = 0; i < in_len; i++)
      in_path[i] = (i % 5 == 4) ? '.' : 'a';
   in_path[in_len] = '\0';

   memset(dst, 0, sizeof(dst));
   fill_pathname(dst, in_path, ".lpl", sizeof(dst));

   /* Result must be NUL-terminated within the buffer. */
   if (memchr(dst, '\0', sizeof(dst)) == NULL)
   {
      printf("[FAILED] fill_pathname did not NUL-terminate within buffer\n");
      failures++;
   }
   else
      printf("[SUCCESS] overlong with-dot input stayed NUL-terminated in buffer\n");

   free(in_path);
}

/* Helper: run fill_pathname with a 64-byte buffer and assert the
 * resulting string matches @want. */
static void check_spec(const char *label, const char *in_path,
      const char *replace, const char *want)
{
   char dst[64];
   memset(dst, 0, sizeof(dst));
   fill_pathname(dst, in_path, replace, sizeof(dst));
   if (strcmp(dst, want) != 0)
   {
      printf("[FAILED] %s: fill_pathname(\"%s\", \"%s\") = \"%s\" (expected \"%s\")\n",
            label, in_path, replace, dst, want);
      failures++;
      return;
   }
   printf("[SUCCESS] %s\n", label);
}

/* Edge case: input is exactly len-1, no extension, replace appended.
 * The first strlcpy returns strlen(in_path) == len-1, no '.' in the
 * truncated copy, _len = len-1, so len - _len = 1.  The second
 * strlcpy gets len=1 and writes only the NUL.  Must not overrun. */
static void test_exact_fit_no_extension(void)
{
   char *region = (char*)malloc(DST_LEN + GUARD_LEN);
   char *dst;
   char in_path[DST_LEN];
   size_t i;

   if (!region)
      abort();
   memset(region, SENTINEL, DST_LEN + GUARD_LEN);
   dst = region;

   for (i = 0; i < DST_LEN - 1; i++)
      in_path[i] = 'b';
   in_path[DST_LEN - 1] = '\0';

   fill_pathname(dst, in_path, ".lpl", DST_LEN);

   for (i = DST_LEN; i < (size_t)(DST_LEN + GUARD_LEN); i++)
   {
      if ((unsigned char)region[i] != SENTINEL)
      {
         printf("[FAILED] fill_pathname overran dst on exact-fit input: byte %zu changed\n", i);
         failures++;
         break;
      }
   }
   if (i == (size_t)(DST_LEN + GUARD_LEN))
      printf("[SUCCESS] exact-fit no-extension input did not overrun destination\n");

   free(region);
}

/* fill_pathname_join() reports the length it wanted, so >= len is how a
 * caller detects truncation. Callers that size a path buffer from a
 * bound held somewhere else rely on that, and on nothing outside the
 * buffer being touched when the join does not fit. */
static void test_join_truncation(void)
{
   char *region = (char*)malloc(DST_LEN + GUARD_LEN);
   char dir[DST_LEN];
   size_t want;
   size_t i;

   if (!region)
      abort();
   memset(region, SENTINEL, DST_LEN + GUARD_LEN);

   for (i = 0; i < DST_LEN - 1; i++)
      dir[i] = 'd';
   dir[DST_LEN - 1] = '\0';

   want = fill_pathname_join(region, dir, "hires.txt", DST_LEN);

   if (want < DST_LEN)
   {
      printf("[FAILED] fill_pathname_join reported %zu for a join that cannot fit in %d\n",
            want, DST_LEN);
      failures++;
   }
   else
      printf("[SUCCESS] oversized join reported truncation (%zu >= %d)\n",
            want, DST_LEN);

   for (i = DST_LEN; i < (size_t)(DST_LEN + GUARD_LEN); i++)
   {
      if ((unsigned char)region[i] != SENTINEL)
      {
         printf("[FAILED] fill_pathname_join overran dst: byte %zu changed\n", i);
         failures++;
         break;
      }
   }
   if (i == (size_t)(DST_LEN + GUARD_LEN))
      printf("[SUCCESS] oversized join did not overrun destination\n");

   if (region[DST_LEN - 1] != '\0')
   {
      printf("[FAILED] fill_pathname_join left dst unterminated\n");
      failures++;
   }

   /* A join that fits reports its own length and inserts one separator. */
   memset(region, SENTINEL, DST_LEN + GUARD_LEN);
   want = fill_pathname_join(region, "/packs/game.hdpack", "tiles.png", DST_LEN);
   if (want != strlen("/packs/game.hdpack/tiles.png")
         || strcmp(region, "/packs/game.hdpack/tiles.png"))
   {
      printf("[FAILED] fitting join gave \"%s\" (%zu)\n", region, want);
      failures++;
   }
   else
      printf("[SUCCESS] fitting join reported its own length\n");

   free(region);
}

/* mingw-w64 has no setenv(). */
static void set_home(const char *home)
{
#ifdef _WIN32
   _putenv_s("HOME", home);
#else
   setenv("HOME", home, 1);
#endif
}

static int path_same(const char *a, const char *b);

#ifdef _WIN32
#define TEST_DRIVE "C:"
#else
#define TEST_DRIVE ""
#endif

/* fill_pathname_abbreviated_or_relative() resolves a relative @in_path
 * against @in_refpath's directory before choosing between the
 * relative and abbreviated forms.  That join still carries its '..'
 * segments, so it can be much longer than the result: a 256-byte
 * output (config_file's '#reference' buffer) must still receive a
 * short reference whose un-normalised join is past 256 bytes. */
static void test_abbreviated_or_relative_long_join(void)
{
   char refpath[PATH_MAX_LENGTH];
   char out[256];
   const char *rel = "../../../../x/preset_b.slangp";
   size_t _len     = 0;
   size_t i;

   set_home("/nonexistent-home");

   _len = strlcpy(refpath, TEST_DRIVE "/r/s/t/u/v/w/", sizeof(refpath));
   for (i = 0; i < 230; i++)
      refpath[_len++] = 'a';
   strlcpy(refpath + _len, "/b/c/d/preset_a.slangp", sizeof(refpath) - _len);

   _len = fill_pathname_abbreviated_or_relative(out, refpath, rel, sizeof(out));
   if (_len != strlen(rel) || !path_same(out, rel))
   {
      printf("[FAILED] long-join reference gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }
   else
      printf("[SUCCESS] long-join reference kept intact\n");

   /* A same-directory reference wins even when the destination
    * cannot hold the full filename. */
   _len = fill_pathname_abbreviated_or_relative(out,
         TEST_DRIVE "/r/a/preset_a.slangp", TEST_DRIVE "/r/a/preset_b.slangp", 8);
   if (_len != strlen("preset_b.slangp") || strcmp(out, "preset_"))
   {
      printf("[FAILED] clipped sibling reference gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }

   _len = fill_pathname_abbreviated_or_relative(out,
         TEST_DRIVE "/r/a/preset_a.slangp", "preset_b.slangp", sizeof(out));
   if (_len != strlen("preset_b.slangp") || strcmp(out, "preset_b.slangp"))
   {
      printf("[FAILED] sibling reference gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }

   /* Shorten in place, keeping the native separator even when
    * the leaf is clipped. */
   strlcpy(out, TEST_DRIVE "/r/a/dir/preset.slangp", sizeof(out));
   _len = fill_pathname_abbreviated_or_relative(out,
         TEST_DRIVE "/r/a/base.slangp", out, 6);
   if (_len != strlen("dir/preset.slangp")
         || strcmp(out, "dir" PATH_DEFAULT_SLASH() "p"))
   {
      printf("[FAILED] clipped absolute child gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }

   /* A shared backslash becomes a directory boundary on normalization. */
   _len = fill_pathname_abbreviated_or_relative(out,
         TEST_DRIVE "/r/a\\base.slangp", TEST_DRIVE "/r/a\\other.slangp",
         sizeof(out));
   if (_len != strlen("other.slangp") || strcmp(out, "other.slangp"))
   {
      printf("[FAILED] shared separator gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }

   /* Native absolute paths can be borrowed only if writing the
    * abbreviation cannot overwrite either input. */
   strlcpy(refpath, TEST_DRIVE "/r/a/base.slangp", sizeof(refpath));
   pathname_conform_slashes_to_os(refpath);
   strlcpy(out, TEST_DRIVE "/r/b/c/other.slangp", sizeof(out));
   pathname_conform_slashes_to_os(out);
   _len = fill_pathname_abbreviated_or_relative(out + 2, refpath,
         out, sizeof(out) - 2);
   if (_len != strlen("../b/c/other.slangp")
         || !path_same(out + 2, "../b/c/other.slangp"))
   {
      printf("[FAILED] output inside path gave \"%s\" (%zu)\n", out + 2, _len);
      failures++;
   }

   strlcpy(out + 2, refpath, sizeof(out) - 2);
   strlcpy(refpath, TEST_DRIVE "/r/b/c/other.slangp", sizeof(refpath));
   pathname_conform_slashes_to_os(refpath);
   _len = fill_pathname_abbreviated_or_relative(out, out + 2,
         refpath, sizeof(out));
   if (_len != strlen("../b/c/other.slangp")
         || !path_same(out, "../b/c/other.slangp"))
   {
      printf("[FAILED] base inside output gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }

   /* The relative form needs the original base even after the
    * abbreviation has overwritten the output. */
   strlcpy(out, TEST_DRIVE "/r/a/base.slangp", sizeof(out));
   _len = fill_pathname_abbreviated_or_relative(out, out,
         TEST_DRIVE "/r/b/c/other.slangp", sizeof(out));
   if (_len != strlen("../b/c/other.slangp")
         || !path_same(out, "../b/c/other.slangp"))
   {
      printf("[FAILED] overlapping base gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }

#ifdef _WIN32
   _len = fill_pathname_abbreviated_or_relative(out,
         "C:/r/a/base.slangp", "D:/r/b/c/other.slangp", sizeof(out));
   if (_len != strlen("D:/r/b/c/other.slangp")
         || !path_same(out, "D:/r/b/c/other.slangp"))
   {
      printf("[FAILED] different drives gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }
#endif

   /* The filename can overlap the output when shortening in place. */
   strlcpy(out, TEST_DRIVE "/r/long-sibling-name.slangp", sizeof(out));
   _len = fill_pathname_abbreviated_or_relative(out,
         TEST_DRIVE "/r/base.slangp", out, sizeof(out));
   if (_len != strlen("long-sibling-name.slangp")
         || strcmp(out, "long-sibling-name.slangp"))
   {
      printf("[FAILED] in-place sibling gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }

#if !defined(_WIN32) && !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
   /* Strip the leading ./ in place and report the full filename length. */
   strlcpy(out, "./preset_b.slangp", sizeof(out));
   _len = fill_pathname_abbreviated_or_relative(out,
         "/r/a/preset_a.slangp", out, 8);
   if (_len != strlen("preset_b.slangp") || strcmp(out, "preset_"))
   {
      printf("[FAILED] truncated relative sibling gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }

   /* A relative path one directory down wins the tie even when
    * clipped to two characters. The input may alias the output. */
   strlcpy(out, "./shaders/test.slangp", sizeof(out));
   _len = fill_pathname_abbreviated_or_relative(out,
         "/r/a/base.slangp", out, 3);
   if (_len != strlen("shaders/test.slangp") || strcmp(out, "sh"))
   {
      printf("[FAILED] clipped child reference gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }

   _len = fill_pathname_abbreviated_or_relative(out,
         "/r/a/base.slangp", "shaders/..", sizeof(out));
   if (!strcmp(out, "shaders/.."))
   {
      printf("[FAILED] child reference skipped parent resolution\n");
      failures++;
   }

   /* Going above root fails lexical resolution. Keep the original
    * join instead of publishing a partially resolved path. */
   _len = fill_pathname_abbreviated_or_relative(out,
         "/r/a/base.slangp", "../../../other.slangp", sizeof(out));
   if (_len != strlen("../../../other.slangp")
         || strcmp(out, "../../../other.slangp"))
   {
      printf("[FAILED] unresolved reference gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }
#endif

   /* Same reference from a shallow preset: the absolute form is
    * shallower than the relative one, so it is chosen. */
   _len = fill_pathname_abbreviated_or_relative(out,
         TEST_DRIVE "/r/a/b/c/d/preset_a.slangp", rel, sizeof(out));
   if (     _len != strlen(TEST_DRIVE "/r/x/preset_b.slangp")
         || !path_same(out, TEST_DRIVE "/r/x/preset_b.slangp"))
   {
      printf("[FAILED] short reference gave \"%s\" (%zu)\n", out, _len);
      failures++;
   }
   else
      printf("[SUCCESS] shallow preset resolves to the absolute path\n");

   /* An absolute path sharing no directory with the preset stays
    * absolute when the relative form would be deeper. */
   _len = fill_pathname_abbreviated_or_relative(out,
         TEST_DRIVE "/r/a/b/c/d/preset_a.slangp", TEST_DRIVE "/z/p.slangp", sizeof(out));
   if (!path_same(out, TEST_DRIVE "/z/p.slangp"))
   {
      printf("[FAILED] absolute reference gave \"%s\"\n", out);
      failures++;
   }
   else
      printf("[SUCCESS] absolute reference preferred over deeper relative\n");
}

#undef TEST_DRIVE

/* Equal but for which slash separates. */
static int path_same(const char *a, const char *b)
{
   for (; *a && *b; a++, b++)
      if (*a != *b && !(PATH_CHAR_IS_SLASH(*a) && PATH_CHAR_IS_SLASH(*b)))
         return 0;
   return *a == *b;
}

static void test_abbreviated_length(void)
{
   char out[32];
   size_t len;
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      set_home(i ? "/h/" : "/h");
      for (len = 0; len <= sizeof(out); len++)
      {
         size_t got;
         memset(out, SENTINEL, sizeof(out));
         got = fill_pathname_abbreviate_special(out, "/h/file", len);
         if (   (len <= 6 ? got < len : got != 6 || !path_same(out, "~/file"))
             || (len && len <= 6 && out[len - 1] != '\0')
             || (len < sizeof(out) && (unsigned char)out[len] != SENTINEL))
         {
            printf("[FAILED] abbreviated length %u at capacity %u\n",
                  (unsigned)got, (unsigned)len);
            failures++;
            return;
         }
      }
   }
   printf("[SUCCESS] abbreviated lengths include the prefix\n");
}

/* fill_pathname_expand_special() replaces '~' and the slash after it.
 * The input is a heap copy, so ASan sees a read past its NUL. */
static void test_expand_special_home(void)
{
   static const char *const in[]   =
         { "~",   "~/",  "~/x",  "~x",   "", "a/~" };
   static const char *const want[] =
         { "/h/", "/h/", "/h/x", "/h/x", "", "a/~" };
   char   out[64];
   size_t i;

   set_home("/h");
   for (i = 0; i < sizeof(in) / sizeof(in[0]); i++)
   {
      size_t n   = strlen(in[i]) + 1;
      char *path = (char*)malloc(n);
      if (!path)
      {
         printf("[FAILED] expand \"%s\": out of memory\n", in[i]);
         failures++;
         continue;
      }
      memcpy(path, in[i], n);
      fill_pathname_expand_special(out, path, sizeof(out));
      free(path);
      if (!path_same(out, want[i]))
      {
         printf("[FAILED] expand \"%s\" gave \"%s\" (expected \"%s\")\n",
               in[i], out, want[i]);
         failures++;
      }
      else
         printf("[SUCCESS] expand \"%s\"\n", in[i]);
   }
}

/* A home directory longer than the buffer: the expansion is cut at the
 * buffer's end and nothing is written past it.  The buffer is a heap
 * block of exactly its size, so ASan sees a write past the end. */
static void test_expand_special_truncation(void)
{
   const size_t len = 8;
   char  *out       = (char*)malloc(len);
   size_t got;

   if (!out)
   {
      printf("[FAILED] expand truncation: out of memory\n");
      failures++;
      return;
   }
   set_home("/a-home-directory-longer-than-the-buffer");
   got = fill_pathname_expand_special(out, "~/file", len);
   if (got != len - 1 || strlen(out) != len - 1
         || strncmp(out, "/a-home", len - 1))
   {
      printf("[FAILED] expand truncation gave \"%s\" (%u)\n",
            out, (unsigned)got);
      failures++;
   }
   else
      printf("[SUCCESS] expand truncation\n");
   free(out);
}

/* A saf:// path is the tree URI serialized with its '%' and '/'
 * escaped, then the path inside the tree. Directly under the tree the
 * parent component is that URI, and the folder it names is the last
 * component of the tree's document ID. */
#define SAF_TREE(id) "saf://content%3A%2F%2Fcom.android.externalstorage.documents%2Ftree%2F" id

static void check_parent_dir_name(const char *label, const char *in,
      size_t len, const char *expected)
{
   char   buf[GUARD_LEN];
   size_t n;
   memset(buf, SENTINEL, sizeof(buf));
   n = fill_pathname_parent_dir_name(buf, in, len);
   if (     strcmp(buf, expected)
         || n != strlen(expected)
         || (unsigned char)buf[len] != SENTINEL)
   {
      printf("[ERROR] parent dir name: %s: got \"%s\" (%u), want \"%s\"\n",
            label, buf, (unsigned)n, expected);
      failures++;
   }
   else
      printf("[SUCCESS] parent dir name: %s\n", label);
}

static void test_parent_dir_name_saf(void)
{
   check_parent_dir_name("plain path", "/roms/snes/game.sfc",
         DST_LEN, "snes");
   check_parent_dir_name("saf folder grant",
         SAF_TREE("primary%253ARoms") "/game.sfc", DST_LEN, "Roms");
   check_parent_dir_name("saf nested folder grant",
         SAF_TREE("primary%253AGames%252FRoms") "/game.sfc", DST_LEN, "Roms");
   check_parent_dir_name("saf lowercase escapes",
         "saf://content%3a%2f%2fcom.android.externalstorage.documents%2ftree%2f1234-ABCD%253aSNES/game.sfc",
         DST_LEN, "SNES");
   check_parent_dir_name("saf volume root",
         SAF_TREE("primary%253A") "/game.sfc", DST_LEN, "");
   check_parent_dir_name("saf subfolder is a plain component",
         SAF_TREE("primary%253ARoms") "/snes/game.sfc", DST_LEN, "snes");
   check_parent_dir_name("saf tree pointing at a document",
         SAF_TREE("primary%253ARoms%2Fdocument%2Fprimary%253ARoms%252Fx") "/game.sfc",
         DST_LEN, "");
   check_parent_dir_name("saf tree longer than the buffer",
         SAF_TREE("primary%253ARoms") "/game.sfc", 16, "Roms");
   check_parent_dir_name("saf name longer than the buffer",
         SAF_TREE("primary%253ARoms") "/game.sfc", 4, "");
   check_parent_dir_name("saf name exactly fits",
         SAF_TREE("primary%253ARoms") "/game.sfc", 5, "Roms");
}

static void check_url(const char *label, char *got, const char *expected)
{
   pathname_make_slashes_portable(got);
   if (strcmp(got, expected))
   {
      printf("[ERROR] %s: got \"%s\", expected \"%s\"\n",
            label, got, expected);
      failures++;
   }
   else
      printf("[SUCCESS] %s\n", label);
}

/* A preset, a config or a playlist on a share names its files relative
 * to itself; the URL has to survive both ways. */
static void test_url_references(void)
{
   static const char *const refs[][4] = {
      /* file, what it refers to, how, and the short form of that */
      { "smb://h/share/cfg/core/a.slangp", "smb://h/share/shaders/x.slang",
         "../../shaders/x.slang", "../../shaders/x.slang" },
      { "smb://h/share/cfg/a.slangp", "smb://h/share/cfg/y.slang",
         "./b/../y.slang", "y.slang" },
      { "nfs://h/exp/a.cfg", "nfs://h/b.cfg", "../b.cfg", "../b.cfg" },
      { "smb://h1/a.cfg", "smb://h2/b.cfg", "smb://h2/b.cfg", "smb://h2/b.cfg" },
      { "smb://h/share/a.cfg", "/b.cfg", "/b.cfg", "/b.cfg" },
      { "/a.cfg", "smb://h/b.cfg", "smb://h/b.cfg", "smb://h/b.cfg" }
   };
   char out[PATH_MAX_LENGTH];
   size_t i;

   for (i = 0; i < sizeof(refs) / sizeof(refs[0]); i++)
   {
      fill_pathname_resolve_relative(out, refs[i][0], refs[i][2], sizeof(out));
      check_url("reference of a URL resolved", out, refs[i][1]);
      fill_pathname_abbreviated_or_relative(out, refs[i][0], refs[i][2],
            sizeof(out));
      check_url("reference of a URL shortened", out, refs[i][3]);
      fill_pathname_abbreviated_or_relative(out, refs[i][0], refs[i][1],
            sizeof(out));
      check_url("absolute reference of a URL shortened", out, refs[i][3]);
   }

   strlcpy(out, "smb://h/../../../a/./b/..", sizeof(out));
   path_resolve_realpath(out, sizeof(out), true);
   check_url("the server is not climbed over", out, "smb://h/a");
   strlcpy(out, "cdrom://drive1.cue", sizeof(out));
   path_resolve_realpath(out, sizeof(out), true);
   check_url("a URL without a path", out, "cdrom://drive1.cue");
   path_relative_to(out, "smb://h1/s/a", "smb://h2/s/", sizeof(out));
   check_url("no way from one server to another", out, "smb://h1/s/a");
}

static void test_resolve_relative_url(void)
{
   char out[512];

   /* A scheme further in is a local name. ".." past the start of such a
    * path must not reach outside the buffer: a sanitizer sees it. */
   strlcpy(out, "a/../../b://c/../../d", sizeof(out));
   path_resolve_realpath(out, sizeof(out), false);
   strlcpy(out, "C://../../../d", sizeof(out));
   path_resolve_realpath(out, sizeof(out), false);
}

int main(void)
{
   {
      char out[32];
      fill_pathname_join_sanitized(out, "core/", "P<>:\"/\\|?*ad", sizeof(out));
      if (strcmp(out, "core/Pad"))
         failures++;
      fill_pathname_join_sanitized(out, "core", NULL, sizeof(out));
      if (strcmp(out, "core"))
         failures++;
      fill_pathname_join_sanitized(out, "core/", "P?ad", 8);
      if (strcmp(out, "core/Pa"))
         failures++;
   }

   /* Documented semantics. */
   check_spec("normal extension replacement preserved",
         "/foo/bar/baz/boo.c", ".asm", "/foo/bar/baz/boo.asm");
   check_spec("no extension -> concatenate replace",
         "foo", ".lpl", "foo.lpl");
   check_spec("empty replace strips extension",
         "foo.c", "", "foo");
   check_spec("dot in dirname does not count as extension",
         "/foo.bar/baz", ".x", "/foo.bar/baz.x");
   check_spec("only the last dot in the basename is stripped",
         "foo.bar.baz", ".x", "foo.bar.x");

   /* Out-of-bounds behavior. */
   test_overlong_input_with_dot();
   test_exact_fit_no_extension();
   test_overlong_input_no_dot();
   test_join_truncation();
   test_abbreviated_or_relative_long_join();
   test_abbreviated_length();
   test_expand_special_home();
   test_expand_special_truncation();
   test_parent_dir_name_saf();
   test_resolve_relative_url();
   test_url_references();

   if (failures)
   {
      printf("\n%d fill_pathname test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll fill_pathname regression tests passed.\n");
   return 0;
}
