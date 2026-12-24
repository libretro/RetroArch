/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (chd_meta_overflow_test.c).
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

/* Regression test for the GDROM_TRACK_METADATA_TAG parser
 * bounds in libretro-common/streams/chd_stream.c::
 * chdstream_get_meta.
 *
 * The .chd metadata blob (read from the disc image via
 * chd_get_metadata into a meta[256] buffer) contains
 * space-separated KEY:VALUE pairs.  Pre-this-patch the
 * TYPE: / SUBTYPE: / PGTYPE: / PGSUB: cases all did:
 *
 *   p   += <tag-len>;
 *   len  = 0;
 *   while (p[len] && p[len] != ' ')
 *      len++;
 *   memcpy(md->FIELD, p, len);
 *   md->FIELD[len] = '\0';
 *
 * The destination fields are:
 *   md->type[64]
 *   md->subtype[32]
 *   md->pgtype[32]
 *   md->pgsub[32]
 *
 * but `len` was bounded only by the surrounding meta[256]
 * buffer (and only loosely, since p[len] could read up to
 * the meta-buffer's NUL terminator).  A malicious .chd with
 * "TYPE:" followed by 200 bytes of non-space content
 * stack-overflowed md->type by ~136 bytes -- enough to
 * corrupt md->subtype, md->pgtype, md->pgsub, and depending
 * on layout the saved frame pointer and return address.
 *
 * Reachability: user loads a malicious .chd file.  Same
 * threat class as the CDFS / BSV file-load bugs.
 *
 * Fix: the SCD-format parser earlier in the same function
 * already had the right pattern (line 166):
 *
 *   if (len == 0 || len >= sizeof(md->type))
 *      return false;
 *
 * Apply the same predicate to all four GDROM-format fields.
 *
 * The parser is chd_stream.c's own, in its libchdr build, and the test
 * is the file it reads its metadata from.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../../../streams/chd_stream.c"

static int failures = 0;

/* The one metadata entry of the image: its tag, its bytes, its length */
static uint32_t    entry_tag;
static const char *entry_data;
static uint32_t    entry_len;

/* As libchdr's: as much of the entry as fits, and nothing after it */
chd_error chd_get_metadata(chd_file *chd, uint32_t searchtag,
      uint32_t searchindex, void *output, uint32_t outputlen,
      uint32_t *resultlen, uint32_t *resulttag, uint8_t *resultflags)
{
   (void)chd; (void)resulttag; (void)resultflags;
   if (searchtag != entry_tag || searchindex)
      return CHDERR_METADATA_NOT_FOUND;
   memcpy(output, entry_data, outputlen < entry_len ? outputlen : entry_len);
   *resultlen = entry_len;
   return CHDERR_NONE;
}
/* Not reached */
chd_error chd_open(const char *filename, int mode, chd_file *parent,
      chd_file **chd)
{
   (void)filename; (void)mode; (void)parent; (void)chd;
   return CHDERR_FILE_NOT_FOUND;
}
void chd_close(chd_file *chd) { (void)chd; }
const chd_header *chd_get_header(chd_file *chd) { (void)chd; return NULL; }
chd_error chd_read(chd_file *chd, uint32_t hunknum, void *buffer)
{
   (void)chd; (void)hunknum; (void)buffer;
   return CHDERR_READ_ERROR;
}

static bool parse_meta(uint32_t tag, metadata_t *md, const char *data,
      size_t len)
{
   entry_tag  = tag;
   entry_data = data;
   entry_len  = (uint32_t)len;
   return chdstream_get_meta(NULL, 0, md);
}

static bool parse_gdrom_meta(metadata_t *md, const char *meta)
{
   return parse_meta(GDROM_TRACK_METADATA_TAG, md, meta, strlen(meta) + 1);
}

/* ---- tests ---- */

static void test_legitimate_metadata(void)
{
   metadata_t md;
   const char *meta = "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE PGTYPE:MODE2_RAW PGSUB:NONE";
   memset(&md, 0, sizeof(md));
   if (!parse_gdrom_meta(&md, meta))
   {
      printf("[ERROR] legitimate metadata rejected\n");
      failures++;
      return;
   }
   if (md.track != 1 || strcmp(md.type, "MODE2_RAW") != 0
         || strcmp(md.subtype, "NONE") != 0)
   {
      printf("[ERROR] legitimate metadata not parsed correctly\n");
      failures++;
      return;
   }
   printf("[SUCCESS] legitimate GDROM metadata parsed correctly\n");
}

static void test_oversize_type_rejected(void)
{
   /* "TYPE:" followed by 200 'A's, no space.  Pre-fix: the
    * memcpy of 200 bytes into md->type[64] OOB-wrote 136
    * bytes past type into subtype, pgtype, pgsub, and beyond.
    * Allocate the metadata struct on the heap with no slack
    * so ASan flags any reintroduction of the unbounded
    * memcpy. */
   metadata_t *md = (metadata_t*)malloc(sizeof(*md));
   char meta[256];
   int rv;
   if (!md) { printf("[ERROR] alloc\n"); failures++; return; }
   memset(md, 0, sizeof(*md));
   memset(meta, 0, sizeof(meta));
   strcpy(meta, "TYPE:");
   memset(meta + 5, 'A', 200);
   meta[205] = '\0';

   rv = parse_gdrom_meta(md, meta);
   if (rv)
   {
      printf("[ERROR] oversize TYPE: was accepted\n");
      failures++;
   }
   else
      printf("[SUCCESS] oversize TYPE: rejected without OOB write\n");

   free(md);
}

static void test_oversize_subtype_rejected(void)
{
   metadata_t *md = (metadata_t*)malloc(sizeof(*md));
   char meta[256];
   int rv;
   if (!md) { printf("[ERROR] alloc\n"); failures++; return; }
   memset(md, 0, sizeof(*md));
   memset(meta, 0, sizeof(meta));
   strcpy(meta, "SUBTYPE:");
   memset(meta + 8, 'B', 100);
   meta[108] = '\0';

   rv = parse_gdrom_meta(md, meta);
   if (rv)
   {
      printf("[ERROR] oversize SUBTYPE: was accepted\n");
      failures++;
   }
   else
      printf("[SUCCESS] oversize SUBTYPE: rejected without OOB write\n");

   free(md);
}

static void test_oversize_pgtype_rejected(void)
{
   metadata_t *md = (metadata_t*)malloc(sizeof(*md));
   char meta[256];
   int rv;
   if (!md) { printf("[ERROR] alloc\n"); failures++; return; }
   memset(md, 0, sizeof(*md));
   memset(meta, 0, sizeof(meta));
   strcpy(meta, "PGTYPE:");
   memset(meta + 7, 'C', 100);
   meta[107] = '\0';

   rv = parse_gdrom_meta(md, meta);
   if (rv)
   {
      printf("[ERROR] oversize PGTYPE: was accepted\n");
      failures++;
   }
   else
      printf("[SUCCESS] oversize PGTYPE: rejected without OOB write\n");

   free(md);
}

static void test_oversize_pgsub_rejected(void)
{
   metadata_t *md = (metadata_t*)malloc(sizeof(*md));
   char meta[256];
   int rv;
   if (!md) { printf("[ERROR] alloc\n"); failures++; return; }
   memset(md, 0, sizeof(*md));
   memset(meta, 0, sizeof(meta));
   strcpy(meta, "PGSUB:");
   memset(meta + 6, 'D', 100);
   meta[106] = '\0';

   rv = parse_gdrom_meta(md, meta);
   if (rv)
   {
      printf("[ERROR] oversize PGSUB: was accepted\n");
      failures++;
   }
   else
      printf("[SUCCESS] oversize PGSUB: rejected without OOB write\n");

   free(md);
}

static void test_field_at_exact_size_boundary(void)
{
   /* TYPE: with exactly sizeof(type) - 1 = 63 chars (the
    * largest legitimate length).  Should still parse. */
   metadata_t md;
   char meta[80];
   int rv;
   memset(&md, 0, sizeof(md));
   memset(meta, 0, sizeof(meta));
   strcpy(meta, "TYPE:");
   memset(meta + 5, 'X', 63);
   meta[5 + 63] = '\0';

   rv = parse_gdrom_meta(&md, meta);
   if (!rv)
   {
      printf("[ERROR] boundary-size TYPE: rejected\n");
      failures++;
   }
   else if (strlen(md.type) != 63)
   {
      printf("[ERROR] boundary-size TYPE: parsed wrong length %u\n",
            (unsigned)strlen(md.type));
      failures++;
   }
   else
      printf("[SUCCESS] boundary-size TYPE: (63 chars) accepted\n");
}

static void test_unterminated(void)
{
   /* Entries of every size with no NUL at their end: nothing past them is
    * read, and nothing left over from elsewhere is taken for their text */
   static const uint32_t tags[4] = { CDROM_TRACK_METADATA2_TAG,
      CDROM_TRACK_METADATA_TAG, GDROM_TRACK_METADATA_TAG, DVD_METADATA_TAG };
   static const char head[] = "TRACK:2 TYPE:MODE1 SUBTYPE:NONE FRAMES:123";
   static char data[600];
   metadata_t  md;
   size_t      t, len;
   int         bad = 0;

   memset(data, ' ', sizeof(data));
   memcpy(data, head, sizeof(head) - 1);
   for (t = 0; t < 4; t++)
      for (len = sizeof(head) - 1; len <= sizeof(data); len++)
         if (     !parse_meta(tags[t], &md, data, len)
               || (t < 3 && (md.track != 2 || md.frames != 123
                     || strcmp(md.type, "MODE1") || strcmp(md.subtype, "NONE"))))
            bad++;
   /* A key all the way to the end of the buffer */
   memset(data, 'X', sizeof(data));
   for (t = 0; t < 3; t++)
      parse_meta(tags[t], &md, data, sizeof(data));
   if (bad)
   {
      printf("[ERROR] %d unterminated entries read wrong\n", bad);
      failures++;
   }
   else
      printf("[SUCCESS] entries without a terminator\n");
}

int main(void)
{
   test_unterminated();
   test_legitimate_metadata();
   test_oversize_type_rejected();
   test_oversize_subtype_rejected();
   test_oversize_pgtype_rejected();
   test_oversize_pgsub_rejected();
   test_field_at_exact_size_boundary();

   if (failures)
   {
      printf("\n%d chd_meta_overflow test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll chd_meta_overflow regression tests passed.\n");
   return 0;
}
