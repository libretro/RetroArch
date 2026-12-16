/* rmp3_audio_span: the frames between a file's tags.
 *
 * A stream from ffmpeg (libmp3lame), with and without its Info tag, is
 * wrapped in the tags MP3 files carry - ID3v2 in front; APE v2, Lyrics3
 * v2 and ID3v1 behind - each holding a copy of real frames from the
 * middle of the stream, the way cover art or an embedded file can hold
 * bytes that pass for frames. The span is the stream's exact bytes, and
 * the pull API decodes the wrapped file to the stream's own samples.
 * Built tags check the other layouts: APE v1, Lyrics3 v1, an appended
 * ID3v2 tag, the enhanced ID3v1 block, and sizes that do not fit.
 *
 *   rmp3_tags_test               the checks (needs ffmpeg with libmp3lame)
 *   rmp3_tags_test --wrap IN OUT IN wrapped as above, for other tests */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>

#include <formats/rmp3.h>

static int fails;
static char dir[256];

static void check(const char *what, int ok)
{
   printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
   if (!ok)
      fails++;
}

static int run(const char *fmt, ...)
{
   char cmd[1024];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(cmd, sizeof(cmd), fmt, ap);
   va_end(ap);
   return system(cmd);
}

static uint8_t *load(const char *path, size_t *size)
{
   uint8_t *data;
   long     n;
   FILE    *f = fopen(path, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   n = ftell(f);
   fseek(f, 0, SEEK_SET);
   data = (uint8_t*)malloc(n > 0 ? (size_t)n : 1);
   if (data && fread(data, 1, (size_t)n, f) != (size_t)n)
   {
      free(data);
      data = NULL;
   }
   fclose(f);
   *size = (size_t)n;
   return data;
}

/* building files */

static uint8_t *buf;
static size_t   n;

static void put(const void *p, size_t k) { memcpy(buf + n, p, k); n += k; }
static void puts_(const char *s) { put(s, strlen(s)); }
static void put8(unsigned v) { buf[n++] = (uint8_t)v; }
static void fill(unsigned v, size_t k) { memset(buf + n, (int)v, k); n += k; }
static void put32le(uint32_t v)
{
   put8(v & 0xff); put8((v >> 8) & 0xff); put8((v >> 16) & 0xff); put8(v >> 24);
}
static void put32be(uint32_t v)
{
   put8(v >> 24); put8((v >> 16) & 0xff); put8((v >> 8) & 0xff); put8(v & 0xff);
}
static void syncsafe(uint32_t v)
{
   put8((v >> 21) & 0x7f); put8((v >> 14) & 0x7f); put8((v >> 7) & 0x7f); put8(v & 0x7f);
}

/* ID3v2.3 with a PRIV frame holding @k bytes of @p */
static void id3v2(const uint8_t *p, size_t k)
{
   puts_("ID3"); put8(3); put8(0); put8(0); syncsafe((uint32_t)(10 + 6 + k));
   puts_("PRIV"); put32be((uint32_t)(6 + k)); put8(0); put8(0);
   puts_("blob"); put8(0); put8(0); put(p, k);
}

/* APE v2, header and footer, with a binary item holding @k bytes of @p */
static void ape(const uint8_t *p, size_t k, int header)
{
   size_t   at = n, items;
   uint32_t size;
   if (header)
      fill(0, 32);
   items = n;
   put32le(5); put32le(0); puts_("Title"); put8(0); puts_("Title");
   put32le((uint32_t)k); put32le(2); puts_("Cover Art (Front)"); put8(0); put(p, k);
   size = (uint32_t)(n - items + 32);
   puts_("APETAGEX"); put32le(header ? 2000 : 1000); put32le(size); put32le(2);
   put32le(header ? 0x80000000u : 0); fill(0, 8);
   if (header)
   {
      memcpy(buf + at, buf + n - 32, 32);
      buf[at + 23] = 0xa0;
   }
}

static void lyrics3v2(void)
{
   puts_("LYRICSBEGIN"); puts_("IND00002"); puts_("10"); puts_("000021LYRICS200");
}

static void id3v1(void)
{
   puts_("TAG"); fill(' ', 30); fill(' ', 30); fill(' ', 30); puts_("2001");
   fill(0, 30); put8(12);
}

/* @mp3 wrapped: its middle copied into an ID3v2 tag in front and an
 * APE tag behind, then Lyrics3 and ID3v1. Returns the offset of the
 * stream's first byte. */
static size_t wrap(const uint8_t *mp3, size_t size)
{
   size_t from = size / 3, k = size / 3, head;
   n = 0;
   id3v2(mp3 + from, k);
   head = n;
   put(mp3, size);
   ape(mp3 + from, k, 1);
   lyrics3v2();
   id3v1();
   return head;
}

static int write_file(const char *path, const uint8_t *p, size_t k)
{
   FILE *f  = fopen(path, "wb");
   int   ok = f && fwrite(p, 1, k, f) == k;
   if (f)
      ok = !fclose(f) && ok;
   return ok;
}

/* All the samples the pull API gives for @p */
static int16_t *decode(const uint8_t *p, size_t k, uint64_t *frames,
      unsigned *channels, uint64_t *stated)
{
   rmp3     dec;
   int16_t *pcm;
   uint64_t cap = 1 << 20;
   *frames = 0;
   if (!rmp3_init_memory(&dec, p, k))
      return NULL;
   *channels = dec.channels;
   *stated   = dec.totalFrames;
   pcm = (int16_t*)malloc((size_t)cap * dec.channels * sizeof(int16_t));
   if (pcm)
      *frames = rmp3_read_s16(&dec, cap, pcm);
   rmp3_uninit(&dec);
   return pcm;
}

static void test_stream(const char *name, const char *args)
{
   char      path[512], what[160];
   uint8_t  *mp3;
   size_t    size = 0, head, a = 0, b = 0;
   int16_t  *ref, *got;
   uint64_t  ref_n = 0, got_n = 0, ref_len = 0, got_len = 0;
   unsigned  ref_ch = 0, got_ch = 0;

   printf("%s (%s):\n", name, args);
   snprintf(path, sizeof(path), "%s/%s.mp3", dir, name);
   if (run("ffmpeg -v error -y -f lavfi -i \"sine=f=440:d=1,volume=0.5\" "
           "-ac 2 -c:a libmp3lame %s '%s'", args, path)
         || !(mp3 = load(path, &size)))
   {
      check("ffmpeg encodes", 0);
      return;
   }
   buf = (uint8_t*)malloc(size * 2 + 4096);
   if (!buf)
   {
      free(mp3);
      return;
   }
   head = wrap(mp3, size);
   rmp3_audio_span(buf, n, &a, &b);
   snprintf(what, sizeof(what), "%s: the span is the stream's bytes", name);
   check(what, a == head && b == head + size);

   ref = decode(mp3, size, &ref_n, &ref_ch, &ref_len);
   got = decode(buf, n, &got_n, &got_ch, &got_len);
   snprintf(what, sizeof(what), "%s: %u frames wrapped, %u without",
         name, (unsigned)got_n, (unsigned)ref_n);
   check(what, ref && got && ref_n > 0 && got_n == ref_n && got_ch == ref_ch
         && got_len == ref_len);
   snprintf(what, sizeof(what), "%s: the same samples", name);
   check(what, ref && got && got_n == ref_n
         && !memcmp(ref, got, (size_t)ref_n * ref_ch * sizeof(int16_t)));
   free(ref);
   free(got);
   free(buf);
   free(mp3);
}

static void span_is(const char *what, size_t want_a, size_t want_b)
{
   size_t a = 0, b = 0;
   rmp3_audio_span(buf, n, &a, &b);
   check(what, a == want_a && b == want_b);
}

static void test_layouts(void)
{
   static const uint8_t frame[8] = { 0xff, 0xfb, 0x90, 0x64, 0, 0, 0, 0 };
   size_t end;

   printf("tags built by hand:\n");
   buf = (uint8_t*)malloc(16384);
   if (!buf)
      return;

   n = 0; fill(0x55, 300);
   span_is("no tags: all frames", 0, 300);

   n = 0; fill(0x55, 300); ape(frame, 8, 0); end = 300;
   span_is("APE v1: footer only", 0, end);

   n = 0; fill(0x55, 300); puts_("LYRICSBEGIN"); puts_("some words");
   puts_("LYRICSEND"); id3v1();
   span_is("Lyrics3 v1 before ID3v1", 0, 300);

   n = 0; fill(0x55, 300); puts_("TAG+"); fill(0, 223); id3v1();
   span_is("ID3v1 with its enhanced block", 0, 300);

   /* ID3v2.4 appended: header and footer */
   n = 0; fill(0x55, 300);
   puts_("ID3"); put8(4); put8(0); put8(0x10); syncsafe(4); put(frame, 4);
   puts_("3DI"); put8(4); put8(0); put8(0x10); syncsafe(4);
   span_is("an ID3v2.4 tag appended, by its footer", 0, 300);

   /* two ID3v2 tags in front, one with a footer */
   n = 0;
   puts_("ID3"); put8(4); put8(0); put8(0x10); syncsafe(4); put(frame, 4);
   puts_("3DI"); put8(4); put8(0); put8(0x10); syncsafe(4);
   puts_("ID3"); put8(3); put8(0); put8(0); syncsafe(8); put(frame, 8);
   end = n; fill(0x55, 300);
   span_is("two ID3v2 tags in front", end, end + 300);

   /* sizes that do not fit are not tags */
   n = 0; fill(0x55, 300); puts_("APETAGEX"); put32le(2000);
   put32le(100000); put32le(0); put32le(0); fill(0, 8);
   span_is("an APE size past the file: not a tag", 0, n);
   n = 0; fill(0x55, 300); puts_("999999LYRICS200");
   span_is("a Lyrics3 size past the file: not a tag", 0, n);
   n = 0; puts_("ID3"); put8(3); put8(0); put8(0); syncsafe(100000);
   fill(0x55, 300);
   span_is("an ID3v2 size past the file: not a tag", 0, n);
   n = 0; puts_("ID3"); put8(3); put8(0); put8(0); put8(0x80); put8(0);
   put8(0); put8(0); fill(0x55, 300);
   span_is("an ID3v2 size that is not syncsafe: not a tag", 0, n);

   /* nothing left: nothing to decode */
   {
      rmp3 dec;
      n = 0; id3v1();
      span_is("a file that is all tag", 0, 0);
      check("which does not open", !rmp3_init_memory(&dec, buf, n));
   }
   check("no data: an empty span", (rmp3_audio_span(NULL, 10, NULL, NULL), 1));
   free(buf);
}

int main(int argc, char **argv)
{
   if (argc == 4 && !strcmp(argv[1], "--wrap"))
   {
      size_t   size = 0;
      uint8_t *mp3  = load(argv[2], &size);
      int      ok;
      if (!mp3 || !(buf = (uint8_t*)malloc(size * 2 + 4096)))
         return 1;
      wrap(mp3, size);
      ok = write_file(argv[3], buf, n);
      free(buf);
      free(mp3);
      return ok ? 0 : 1;
   }
   if (system("ffmpeg -version >/dev/null 2>&1") != 0)
   {
      printf("rmp3_tags_test: ffmpeg is required (with libmp3lame)\n");
      return 1;
   }
   snprintf(dir, sizeof(dir), "/tmp/rmp3_tags_test.%d", (int)getpid());
   if (run("mkdir -p '%s'", dir))
      return 1;

   test_stream("bare", "-id3v2_version 0 -write_xing 0");
   test_stream("gapless", "-id3v2_version 0");
   test_layouts();

   run("rm -rf '%s'", dir);
   printf("rmp3_tags_test: %s (%d failure%s)\n", fails ? "FAIL" : "PASS",
         fails, fails == 1 ? "" : "s");
   return fails ? 1 : 0;
}
