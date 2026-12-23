/* rmp3's gapless playback: the Xing/Info tag frame and LAME's encoder
 * delay and padding.
 *
 * Streams from ffmpeg (libmp3lame) with its Info tag, of a length that
 * is no whole number of frames: the pull API must give exactly the
 * samples that went in, the same ones ffmpeg's own decoder gives when
 * it trims (to a rounding step), and seek in those terms. A stream
 * without the tag decodes as before. The stream API, asked to
 * (rmp3_stream_set_gapless), gives the same samples from any window into
 * any room, with an ID3v2 tag in front or not. Tags built here check the side
 * information offsets (MPEG-1/2, mono, CRC), VBRI and a cut-off tag.
 *
 * The tag's delay is set to LAME's 576 where the encoder wrote another.
 *
 * Needs ffmpeg with libmp3lame in PATH; a missing tool is a failure. */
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

static void put_be32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24);
   p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >> 8);
   p[3] = (uint8_t)v;
}

/* LAME's own encoder delay, the same at every rate */
#define LAME_DELAY 576

/* FFmpeg's CRC of the tag: CRC-16 (0xA001, reflected) over the frame's
 * first 190 bytes, zero past its end, the CRC field read as zero */
static unsigned tag_crc(const uint8_t *frame, size_t frame_bytes,
      size_t crc_at)
{
   unsigned c = 0;
   size_t   i;
   int      b;
   for (i = 0; i < 190; i++)
   {
      c ^= (i < frame_bytes && (i < crc_at || i >= crc_at + 2))
         ? frame[i] : 0;
      for (b = 0; b < 8; b++)
         c = (c & 1) ? (c >> 1) ^ 0xA001 : c >> 1;
   }
   return c & 0xFFFF;
}

/* The fixture's tag carries LAME's delay. FFmpeg 9.1 writes 47 for
 * MPEG-2 (576 less the decoder's 529), and its own decoder trims by it:
 * both decoders would agree on 529 samples of leading silence. The delay
 * goes back to 576 and the padding to what is left, the CRC with them.
 * Returns 0 where the tag is not as expected. */
static int tag_set_lame_delay(uint8_t *mp3, size_t size, unsigned frames)
{
   rmp3_vbr_tag tag;
   size_t   info, lame, next;
   uint32_t flags;
   long     padding;
   if (size < 4 || !rmp3_parse_vbr_tag(mp3, size, &tag) || !tag.has_delay)
      return 0;
   if (tag.encoder_delay == LAME_DELAY)
      return 1;
   for (info = 4; info + 8 <= size && info < 64; info++)
      if (!memcmp(mp3 + info, "Info", 4) || !memcmp(mp3 + info, "Xing", 4))
         break;
   if (info + 8 > size || info >= 64)
      return 0;
   flags = ((uint32_t)mp3[info + 4] << 24) | ((uint32_t)mp3[info + 5] << 16)
         | ((uint32_t)mp3[info + 6] << 8) | mp3[info + 7];
   lame  = info + 8 + ((flags & 1) ? 4 : 0) + ((flags & 2) ? 4 : 0)
         + ((flags & 4) ? 100 : 0) + ((flags & 8) ? 4 : 0);
   /* The tag frame's body ends in zeros: the next 0xFF is a header */
   for (next = lame + 36; next + 1 < size; next++)
      if (mp3[next] == 0xFF && mp3[next + 1] == mp3[1])
         break;
   if (next + 1 >= size || !tag.frames
         || tag_crc(mp3, next, lame + 34)
         != (((unsigned)mp3[lame + 34] << 8) | mp3[lame + 35]))
      return 0;
   padding = (long)tag.frames * (long)tag.frame_samples
           - LAME_DELAY - (long)frames;
   if (padding < 0 || padding > 0xFFF)
      return 0;
   printf("  (the encoder wrote delay %u, padding %u; set to %u, %ld)\n",
         (unsigned)tag.encoder_delay, (unsigned)tag.encoder_padding,
         LAME_DELAY, padding);
   mp3[lame + 21] = (uint8_t)(LAME_DELAY >> 4);
   mp3[lame + 22] = (uint8_t)(((LAME_DELAY & 15) << 4) | (padding >> 8));
   mp3[lame + 23] = (uint8_t)padding;
   flags          = tag_crc(mp3, next, lame + 34);
   mp3[lame + 34] = (uint8_t)(flags >> 8);
   mp3[lame + 35] = (uint8_t)flags;
   return 1;
}

/* The stream API over @in, @window bytes at a time, into @cap frames at
 * a time (0: counted, not decoded). With @seek, a tag's bytes are gone
 * past instead of handed over. Returns the frames that came out, or -1
 * when it stops anywhere but at the end. */
static long stream_run(rmp3_stream_t *s, const uint8_t *in, size_t size,
      size_t at, size_t window, size_t cap, int f32, int seek, void *out,
      size_t *handed)
{
   size_t   filled = 0;
   uint64_t done   = 0;
   unsigned ch     = 1;
   long     idle   = 0;
   *handed = 0;
   for (;;)
   {
      size_t rd = 0, wr = 0;
      int    r;
      rmp3_stream_info(s, &ch, NULL);
      if (f32)
         rmp3_stream_set_out_f32(s, cap ? (float*)out + done * ch : NULL, cap);
      else
         rmp3_stream_set_out_s16(s, cap ? (int16_t*)out + done * ch : NULL, cap);
      rmp3_stream_set_in(s, in + at, filled);
      r       = rmp3_stream_process(s, &rd, &wr);
      at     += rd;
      filled -= rd;
      done   += wr;
      if (r == RMP3_STREAM_END)
         return (long)done;
      if (r == RMP3_STREAM_ERROR || (idle = rd || wr ? 0 : idle + 1) > 8)
         return -1;
      if (r == RMP3_STREAM_NEED_IN)
      {
         size_t more = window;
         if (seek && !filled)
            at += (size_t)rmp3_stream_skip_in(s, size - at);
         if (more > size - at - filled)
            more = size - at - filled;
         if (!more)
            rmp3_stream_set_eof(s);
         filled  += more;
         *handed += more;
      }
   }
}

/* The stream gives what the pull API does, however it is fed. */
static void test_streaming(const char *name, const uint8_t *mp3, size_t size,
      unsigned channels)
{
   static const size_t windows[] = { 1, 417, 4096, 16384, (size_t)-1 };
   static const size_t caps[]    = { 1, 100, 1152, 5000 };
   const size_t   tag   = 300000;
   rmp3          *dec   = (rmp3*)calloc(1, sizeof(*dec));
   uint8_t       *file  = (uint8_t*)calloc(1, tag + size);
   size_t         max   = 0, handed = 0;
   int16_t       *ref   = NULL, *got = NULL;
   float         *reff  = NULL, *gotf = NULL;
   long           total = 0, n;
   unsigned       w, c;
   int            same = 1, samef = 1, counted = 1, again = 1;
   int            tagged = 1, sought = 1, plain;
   rmp3_stream_t *s    = rmp3_stream_new();
   char           what[160];

   /* a tag of 299990 bytes behind its header, in 7-bit digits, with a
    * frame's header in it */
   memcpy(file, "ID3\4", 4);
   file[6] = (uint8_t)((299990 >> 21) & 127);
   file[7] = (uint8_t)((299990 >> 14) & 127);
   file[8] = (uint8_t)((299990 >> 7) & 127);
   file[9] = (uint8_t)(299990 & 127);
   memcpy(file + 5000, mp3, 2000);
   memcpy(file + tag, mp3, size);

   if (!s || !rmp3_init_memory(dec, mp3, size))
   {
      check("the stream opens", 0);
      goto done;
   }
   max   = (size_t)dec->totalFrames + 120000;
   ref   = (int16_t*)malloc(max * channels * sizeof(int16_t));
   got   = (int16_t*)malloc((max + 5000) * channels * sizeof(int16_t));
   reff  = (float*)malloc(max * channels * sizeof(float));
   gotf  = (float*)malloc((max + 5000) * channels * sizeof(float));
   total = (long)rmp3_read_s16(dec, max, ref);
   rmp3_init_memory(dec, mp3, size);
   rmp3_read_f32(dec, max, reff);

   for (w = 0; w < sizeof(windows) / sizeof(windows[0]); w++)
      for (c = 0; c < sizeof(caps) / sizeof(caps[0]); c++)
      {
         size_t bytes = (size_t)total * channels;
         if (windows[w] == 1 && caps[c] < 1152)
            continue;
         rmp3_stream_reset(s);
         rmp3_stream_set_gapless(s, 1);
         n     = stream_run(s, mp3, size, 0, windows[w], caps[c], 0, 0, got,
               &handed);
         same &= n == total && !memcmp(got, ref, bytes * sizeof(int16_t));
         rmp3_stream_reset(s);
         n      = stream_run(s, mp3, size, 0, windows[w], caps[c], 1, 0, gotf,
               &handed);
         samef &= n == total && !memcmp(gotf, reff, bytes * sizeof(float));
      }
   snprintf(what, sizeof(what), "%s: the stream gives the same samples", name);
   check(what, same);
   check("... and the same in float", samef);

   rmp3_stream_reset(s);
   counted = stream_run(s, mp3, size, 0, 16384, 0, 0, 0, NULL, &handed) == total
      && rmp3_stream_length(s) == dec->totalFrames;
   check("a walk without decoding counts as many", counted);

   /* from what the walk found: neither the tag frame nor a tag again */
   n     = (long)rmp3_stream_rewind(s);
   again = n == (long)((dec->pData - mp3) + dec->dataStart)
      && stream_run(s, mp3, size, (size_t)n, 16384, 1152, 0, 0, got, &handed)
         == total
      && !memcmp(got, ref, (size_t)total * channels * sizeof(int16_t));
   check("a rewound stream plays the same again", again);

   for (w = 1; w < sizeof(windows) / sizeof(windows[0]); w++)
   {
      rmp3_stream_reset(s);
      n       = stream_run(s, file, tag + size, 0, windows[w], 1152, 0, 0, got,
            &handed);
      tagged &= n == total
         && !memcmp(got, ref, (size_t)total * channels * sizeof(int16_t));
      rmp3_stream_reset(s);
      n       = stream_run(s, file, tag + size, 0, windows[w], 1152, 0, 1, got,
            &handed);
      sought &= n == total
         && !memcmp(got, ref, (size_t)total * channels * sizeof(int16_t))
         && (windows[w] > tag || handed < size + 2 * 16384);
   }
   check("a long ID3v2 tag in front is passed over", tagged);
   check("... without reading it where the caller seeks", sought);

   /* not asked for: every sample of every frame, as ever */
   rmp3_stream_reset(s);
   rmp3_stream_set_gapless(s, 0);
   n     = stream_run(s, mp3, size, 0, 16384, 1152, 0, 0, got, &handed);
   plain = n % 576 == 0 && n >= total && !rmp3_stream_length(s);
   check("without it, whole frames", plain);

done:
   rmp3_stream_free(s);
   free(gotf);
   free(reff);
   free(got);
   free(ref);
   free(file);
   free(dec);
}

/* A stream through ffmpeg: encoded from @frames samples of a sine, and
 * decoded again by ffmpeg, which trims by the tag. */
static void test_stream(const char *name, const char *args,
      unsigned frames, unsigned rate, unsigned channels)
{
   char      mp3_path[512], ref_path[512], what[160];
   uint8_t  *mp3, *ref;
   size_t    mp3_size = 0, ref_size = 0;
   int16_t  *pcm;
   rmp3     *dec;
   uint64_t  got, i, n, worst = 0;
   rmp3_vbr_tag tag;

   printf("%s (%s):\n", name, args);
   snprintf(mp3_path, sizeof(mp3_path), "%s/%s.mp3", dir, name);
   snprintf(ref_path, sizeof(ref_path), "%s/%s.raw", dir, name);
   if (run("ffmpeg -v error -y -f lavfi -i \"sine=f=440:r=%u,volume=0.5\" "
           "-af atrim=end_sample=%u -ac %u %s -c:a libmp3lame "
           "-id3v2_version 0 '%s'", rate, frames, channels, args, mp3_path))
   {
      check("ffmpeg encodes", 0);
      return;
   }
   mp3 = load(mp3_path, &mp3_size);
   if (!mp3 || !tag_set_lame_delay(mp3, mp3_size, frames))
   {
      check("the encoder's tag carries LAME's delay or can be set to it", 0);
      free(mp3);
      return;
   }
   {
      FILE *f = fopen(mp3_path, "wb");
      int   ok = f && fwrite(mp3, 1, mp3_size, f) == mp3_size;
      if (f)
         ok = !fclose(f) && ok;
      if (!ok || run("ffmpeg -v error -y -i '%s' -f s16le '%s'",
               mp3_path, ref_path))
      {
         check("ffmpeg decodes", 0);
         free(mp3);
         return;
      }
   }
   ref = load(ref_path, &ref_size);
   dec = (rmp3*)calloc(1, sizeof(*dec));
   pcm = (int16_t*)malloc(((size_t)frames + 4096) * channels * sizeof(int16_t));
   if (!mp3 || !ref || !dec || !pcm || !rmp3_init_memory(dec, mp3, mp3_size))
   {
      check("the stream opens", 0);
      goto done;
   }

   check("the first frame is an Info tag with LAME's delay",
         rmp3_parse_vbr_tag(mp3, mp3_size, &tag) && tag.has_delay);
   snprintf(what, sizeof(what), "%s: the length is known up front", name);
   check(what, dec->totalFrames == frames);

   got = rmp3_read_s16(dec, (uint64_t)frames + 4096, pcm);
   snprintf(what, sizeof(what), "%s: %u samples in, %u out", name,
         frames, (unsigned)got);
   check(what, got == frames);

   n = ref_size / (channels * sizeof(int16_t));
   snprintf(what, sizeof(what), "%s: ffmpeg's trimmed decode is as long", name);
   check(what, n == got);
   if (n > got)
      n = got;
   for (i = 0; i < n * channels; i++)
   {
      int16_t  r = (int16_t)(ref[2 * i] | (ref[2 * i + 1] << 8));
      uint64_t d = (uint64_t)(r > pcm[i] ? r - pcm[i] : pcm[i] - r);
      if (d > worst)
         worst = d;
   }
   snprintf(what, sizeof(what), "%s: the same samples, off by at most %u",
         name, (unsigned)worst);
   check(what, n > 0 && worst <= 1);

   /* A seek counts from the trimmed start. */
   {
      int16_t  one[2] = {0, 0};
      uint64_t to     = (uint64_t)frames / 3;
      check("a seek lands on the sample the read gave",
            rmp3_seek_to_frame(dec, to)
            && rmp3_read_s16(dec, 1, one) == 1
            && one[0] == pcm[to * channels]);
      check("a seek reads to the same end",
            rmp3_seek_to_frame(dec, to)
            && rmp3_read_s16(dec, (uint64_t)frames, pcm) == frames - to);
      check("nothing past the end",
            rmp3_read_s16(dec, 16, pcm) == 0);
   }
   test_streaming(name, mp3, mp3_size, channels);

done:
   free(pcm);
   free(dec);
   free(ref);
   free(mp3);
}

/* Without a tag nothing is trimmed: whole frames, the first included. */
static void test_untagged(void)
{
   char      path[512];
   uint8_t  *mp3;
   size_t    size = 0;
   rmp3     *dec;
   int16_t  *pcm;
   uint64_t  got;
   rmp3_vbr_tag tag;

   printf("no tag (-write_xing 0):\n");
   snprintf(path, sizeof(path), "%s/untagged.mp3", dir);
   if (run("ffmpeg -v error -y -f lavfi -i \"sine=f=440:r=44100\" "
           "-af atrim=end_sample=50000 -c:a libmp3lame -write_xing 0 "
           "-id3v2_version 0 '%s'", path))
   {
      check("ffmpeg encodes", 0);
      return;
   }
   mp3 = load(path, &size);
   dec = (rmp3*)calloc(1, sizeof(*dec));
   pcm = (int16_t*)malloc(65536 * 2 * sizeof(int16_t));
   if (!mp3 || !dec || !pcm || !rmp3_init_memory(dec, mp3, size))
      check("the stream opens", 0);
   else
   {
      check("the first frame is no tag", !rmp3_parse_vbr_tag(mp3, size, &tag));
      check("the length is not known", dec->totalFrames == 0);
      got = rmp3_read_s16(dec, 65536, pcm);
      check("whole frames, delay and padding kept",
            got % 1152 == 0 && got >= 50000 + RMP3_DECODER_DELAY);
      test_streaming("untagged", mp3, size, 1);
   }
   free(pcm);
   free(dec);
   free(mp3);
}

/* Tags laid out by hand, in a frame of zeros behind the header. */
static void test_layouts(void)
{
   static const struct
   {
      const char *what;
      uint8_t     h1, h3;
      size_t      side;
      unsigned    samples;
   } layouts[] = {
      { "MPEG-1 stereo: the tag 32 bytes in",  0xFB, 0x44, 32, 1152 },
      { "MPEG-1 mono: 17 bytes in",            0xFB, 0xC4, 17, 1152 },
      { "MPEG-1 with a CRC: 2 more",           0xFA, 0x44, 34, 1152 },
      { "MPEG-2 stereo: 17 bytes in",          0xF3, 0x44, 17, 576  },
      { "MPEG-2 mono: 9 bytes in",             0xF3, 0xC4, 9,  576  },
   };
   uint8_t      frame[1024];
   rmp3_vbr_tag tag;
   unsigned     k;

   printf("tags built by hand:\n");
   for (k = 0; k < sizeof(layouts) / sizeof(layouts[0]); k++)
   {
      uint8_t *p;
      memset(frame, 0, sizeof(frame));
      frame[0] = 0xFF;
      frame[1] = layouts[k].h1;
      frame[2] = 0x90;
      frame[3] = layouts[k].h3;
      p = frame + 4 + layouts[k].side;
      memcpy(p, "Info", 4);
      put_be32(p + 4, 1 | 2 | 8);
      put_be32(p + 8, 77);
      put_be32(p + 12, 12345);
      memcpy(p + 20, "LAME3.100", 9);
      /* delay 576, padding 1000 */
      p[20 + 21] = 576 >> 4;
      p[20 + 22] = (uint8_t)(((576 & 15) << 4) | (1000 >> 8));
      p[20 + 23] = 1000 & 0xFF;
      check(layouts[k].what,
            rmp3_parse_vbr_tag(frame, sizeof(frame), &tag)
            && tag.frames == 77 && tag.bytes == 12345
            && tag.has_delay && tag.encoder_delay == 576
            && tag.encoder_padding == 1000
            && tag.frame_samples == layouts[k].samples);
   }

   /* Xing without LAME's extension: a tag, no delay. */
   memset(frame, 0, sizeof(frame));
   frame[0] = 0xFF; frame[1] = 0xFB; frame[2] = 0x90; frame[3] = 0x44;
   memcpy(frame + 36, "Xing", 4);
   put_be32(frame + 40, 1);
   put_be32(frame + 44, 9);
   check("Xing without LAME's extension: no delay",
         rmp3_parse_vbr_tag(frame, sizeof(frame), &tag)
         && tag.frames == 9 && !tag.has_delay);
   check("a tag cut off before its fields is still a tag, with none",
         rmp3_parse_vbr_tag(frame, 46, &tag) && tag.frames == 0);
   check("too short for the tag: no tag",
         !rmp3_parse_vbr_tag(frame, 39, &tag));

   memset(frame, 0, sizeof(frame));
   frame[0] = 0xFF; frame[1] = 0xFB; frame[2] = 0x90; frame[3] = 0x44;
   memcpy(frame + 36, "VBRI", 4);
   put_be32(frame + 46, 4321);
   put_be32(frame + 50, 55);
   check("VBRI: bytes and frames",
         rmp3_parse_vbr_tag(frame, sizeof(frame), &tag)
         && tag.is_vbri && tag.frames == 55 && tag.bytes == 4321);

   check("no header: no tag", !rmp3_parse_vbr_tag(frame + 1, 100, &tag));
}

int main(void)
{
   if (system("ffmpeg -version >/dev/null 2>&1") != 0)
   {
      printf("rmp3_gapless_test: ffmpeg is required (with libmp3lame)\n");
      return 1;
   }
   snprintf(dir, sizeof(dir), "/tmp/rmp3_gapless_test.%d", (int)getpid());
   if (run("mkdir -p '%s'", dir))
      return 1;

   test_stream("stereo_128k", "-b:a 128k", 100003, 44100, 2);
   test_stream("mono_vbr", "-q:a 4", 77777, 44100, 1);
   test_stream("mpeg2_22k", "-b:a 32k", 33333, 22050, 2);
   test_untagged();
   test_layouts();

   run("rm -rf '%s'", dir);
   printf("rmp3_gapless_test: %s (%d failure%s)\n", fails ? "FAIL" : "PASS",
         fails, fails == 1 ? "" : "s");
   return fails ? 1 : 0;
}
