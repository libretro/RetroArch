/* The still loader, driven the ways its callers drive it:
 *
 *   1  a whole buffer in one untimed step decodes to what
 *      image_texture_load_buffer gives, pixel for pixel
 *   2  timed steps against a fake clock: a deadline already passed
 *      still runs one iteration, and the step that completes the
 *      transfer does not go on into the pixels
 *   3  a prefix that grows: the loader waits at the frontier and
 *      finishes once the rest has arrived, with the same pixels
 *   4  an abort hook that fires fails the decode and leaks nothing
 *   5  the APNG verdict: a still, an animation, an incomplete read
 *   6  the request's channel order is answered and honoured
 *   7  image_texture_scale: the cap, the whole-factor upscale, and
 *      a half-float image left alone
 *   8  image_texture_load_set: a set of files decoded together, an
 *      unreadable one left empty, every index run exactly once
 *
 * The PNG is built here - RGB, every row filter 0, the zlib stream
 * stored and split across many small IDATs so the transfer has many
 * iterations to be budgeted. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <encodings/crc32.h>
#include <formats/image.h>
#include <formats/rbmp.h>
#include <formats/data_transfer.h>
#include <formats/rjpeg_encode.h>
#include <formats/image_orientation.h>
#include <formats/rwebp.h>
#include <formats/rvp8.h>
#include <retro_endianness.h>
#include "../image_cms/jpeg_fixtures.h"
#include "../image_cms/webp_fixtures.h"
#include <streams/image_texture_file.h>
#include <streams/file_stream.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#define W 24
#define H 16
#define IDAT_SPLIT 64

static int fails;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL: %s\n", msg); \
         fails++; \
      } \
      else \
         printf("ok:   %s\n", msg); \
   } while (0)

static void put_be32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24);
   p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >>  8);
   p[3] = (uint8_t)(v      );
}

static size_t png_chunk(uint8_t *out, const char *type,
      const uint8_t *data, size_t len)
{
   uint32_t c;
   put_be32(out, (uint32_t)len);
   memcpy(out + 4, type, 4);
   if (len)
      memcpy(out + 8, data, len);
   c = encoding_crc32(0, out + 4, 4);
   if (len)
      c = encoding_crc32(c, data, len);
   put_be32(out + 8 + len, c);
   return 12 + len;
}

/* R = x, G = y, B = x ^ y */
static uint32_t expect_argb(unsigned x, unsigned y)
{
   return 0xff000000u | ((x & 0xff) << 16) | ((y & 0xff) << 8) | ((x ^ y) & 0xff);
}

static uint32_t expect_rgba(unsigned x, unsigned y)
{
   return 0xff000000u | (((x ^ y) & 0xff) << 16) | ((y & 0xff) << 8) | (x & 0xff);
}

static uint8_t *make_png_size(size_t *out_len, bool apng,
      unsigned width, unsigned height, size_t split, unsigned channels)
{
   static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
   size_t raw_len = (size_t)height * (width * channels + 1);
   uint8_t *raw   = (uint8_t*)malloc(raw_len);
   size_t zcap    = raw_len + (raw_len / 65535 + 2) * 5 + 8;
   uint8_t *z     = (uint8_t*)malloc(zcap);
   uint8_t *png   = (uint8_t*)malloc(zcap + 4096 + (zcap / split + 2) * 12);
   size_t zlen = 0, off, len = 0;
   uint32_t s1 = 1, s2 = 0;
   unsigned x, y;

   if (!raw || !z || !png)
      exit(1);
   for (y = 0; y < height; y++)
   {
      uint8_t *row = raw + y * (width * channels + 1);
      row[0] = 0;
      for (x = 0; x < width; x++)
      {
         row[1 + x * channels] = (uint8_t)x;
         row[2 + x * channels] = (uint8_t)y;
         row[3 + x * channels] = (uint8_t)(x ^ y);
         if (channels == 4)
            row[4 + x * channels] = 255;
      }
   }
   z[zlen++] = 0x78;
   z[zlen++] = 0x01;
   for (off = 0; off < raw_len; )
   {
      size_t blk = raw_len - off;
      if (blk > 65535)
         blk = 65535;
      z[zlen++] = (off + blk >= raw_len) ? 0x01 : 0x00;
      z[zlen++] = (uint8_t)(blk & 0xff);
      z[zlen++] = (uint8_t)(blk >> 8);
      z[zlen++] = (uint8_t)(~blk & 0xff);
      z[zlen++] = (uint8_t)(~(blk >> 8) & 0xff);
      memcpy(z + zlen, raw + off, blk);
      zlen += blk;
      off  += blk;
   }
   for (off = 0; off < raw_len; off++)
   {
      s1 = (s1 + raw[off]) % 65521;
      s2 = (s2 + s1)       % 65521;
   }
   put_be32(z + zlen, (s2 << 16) | s1);
   zlen += 4;

   memcpy(png, sig, 8);
   len = 8;
   {
      uint8_t ihdr[13];
      put_be32(ihdr,     width);
      put_be32(ihdr + 4, height);
      ihdr[8]  = 8;
      ihdr[9]  = channels == 4 ? 6 : 2;
      ihdr[10] = 0;
      ihdr[11] = 0;
      ihdr[12] = 0;
      len += png_chunk(png + len, "IHDR", ihdr, 13);
   }
   if (apng)
   {
      uint8_t actl[8];
      put_be32(actl,     1);   /* frames */
      put_be32(actl + 4, 0);   /* plays  */
      len += png_chunk(png + len, "acTL", actl, 8);
   }
   for (off = 0; off < zlen; off += split)
   {
      size_t c = zlen - off;
      if (c > split)
         c = split;
      len += png_chunk(png + len, "IDAT", z + off, c);
   }
   len += png_chunk(png + len, "IEND", NULL, 0);
   free(raw);
   free(z);
   *out_len = len;
   return png;
}

static uint8_t *make_png(size_t *out_len, bool apng)
{
   return make_png_size(out_len, apng, W, H, IDAT_SPLIT, 3);
}

static int pixels_match(const struct texture_image *img, bool rgba)
{
   unsigned x, y;
   if (!img->pixels || img->width != W || img->height != H)
      return 0;
   for (y = 0; y < H; y++)
      for (x = 0; x < W; x++)
         if (img->pixels[y * W + x] != (rgba ? expect_rgba(x, y) : expect_argb(x, y)))
            return 0;
   return 1;
}

/* Every read advances the fake clock one quantum */
static int64_t fake_now_v = 1000000;
static int64_t fake_now(void)
{
   fake_now_v += 250;
   return fake_now_v;
}

typedef struct
{
   struct texture_image *imgs;
   unsigned calls;
   bool ready;
} prefix_test_t;

static void check_prefix(void *ud)
{
   prefix_test_t *test = (prefix_test_t*)ud;
   test->calls++;
   test->ready = test->imgs[0].pixels && test->imgs[1].pixels
         && pixels_match(&test->imgs[0], false)
         && pixels_match(&test->imgs[1], false);
}

static void caller_work(void *ud)
{
   uintptr_t *state = (uintptr_t*)ud;
   state[0]++;
#ifdef HAVE_THREADS
   state[1] = sthread_get_current_thread_id();
#endif
}

static void set_hit(unsigned i, void *ud)
{
   ((unsigned*)ud)[i]++;
}

static int aborts;
static bool abort_now(void *ud)
{
   (void)ud;
   aborts++;
   return true;
}

/* A compressed image read from a file keeps the bytes it was read
 * into; one from a caller's buffer takes a copy of them. */
static void check_compressed_source(void)
{
   static uint8_t dds[128 + 24];
   static const char *path = "image_loader_keep.dds";
   struct texture_image img;
   image_texture_request_t req;
   FILE *f;

   memset(dds, 0, sizeof(dds));
   memcpy(dds, "DDS ", 4);
   dds[4]  = 124;
   dds[8]  = 0x07; dds[9] = 0x10; /* caps, height, width, pixel format */
   dds[12] = 4;                   /* height */
   dds[16] = 4;                   /* width */
   dds[28] = 3;                   /* 4x4, 2x2 and 1x1 */
   dds[76] = 32;                  /* pixel format size */
   dds[80] = 4;                   /* fourcc */
   memcpy(dds + 84, "DXT1", 4);
   memset(dds + 128, 0x5a, 8);
   memset(dds + 136, 0xa5, 8);
   memset(dds + 144, 0x33, 8);

   memset(&req, 0, sizeof(req));
   req.want_compressed = true;

   memset(&img, 0, sizeof(img));
   CHECK(image_texture_load_buffer_request(&img, IMAGE_TYPE_DDS, dds,
            sizeof(dds), &req, NULL, NULL) && img.compressed,
         "a DDS from a buffer gives its compressed payload");
   if (img.compressed)
   {
      struct texture_compressed *tc = img.compressed;
      CHECK(!img.compressed->source && img.compressed->storage != dds,
            "and copies it: the buffer is the caller's");
      CHECK(tc->mips == (struct texture_mip*)(tc + 1) && tc->num_mips == 3
            && tc->storage == tc->mips + 3, "one allocation for private mips");
      dds[144] = 0;
      CHECK(tc->num_mips == 3 && tc->mips[2].width == 1
            && *(const uint8_t*)tc->mips[2].data == 0x33,
            "last mip survives caller buffer reuse");
      dds[144] = 0x33;
      CHECK(image_texture_realize_rgba(&img) && img.pixels,
            "private mip CPU fallback");
   }
   image_texture_free(&img);

   if (!(f = fopen(path, "wb")))
      return;
   fwrite(dds, 1, sizeof(dds), f);
   fclose(f);
   memset(&img, 0, sizeof(img));
   CHECK(image_texture_load_request(&img, path, &req, NULL, NULL)
         && img.compressed, "a DDS from a file gives its compressed payload");
   if (img.compressed)
   {
      CHECK(img.compressed->source != NULL,
            "and keeps the bytes it was read into");
      CHECK(!memcmp(img.compressed->mips[0].data, dds + 128, 8),
            "where the first mip lies");
      CHECK(img.compressed->mips == (struct texture_mip*)(img.compressed + 1)
            && img.compressed->num_mips == 3
            && !memcmp(img.compressed->mips[2].data, dds + 144, 8),
            "file mip table points into retained source");
      CHECK(image_texture_realize_rgba(&img) && img.pixels,
            "retained mip CPU fallback");
   }
   image_texture_free(&img);
   remove(path);

   /* Callers can still supply independently owned parts. */
   img.compressed = (struct texture_compressed*)calloc(1, sizeof(*img.compressed));
   if (img.compressed)
   {
      img.compressed->mips = (struct texture_mip*)calloc(1, sizeof(struct texture_mip));
      img.compressed->storage = malloc(sizeof(dds));
      image_texture_free(&img);
      CHECK(!img.compressed, "release separately allocated compressed payload");
   }
}

static void *rows_begin(void *user, unsigned w, unsigned h)
{
   return w == W && h == H ? user : NULL;
}

static void rows_put(void *user, unsigned y, const uint8_t *px)
{
   /* Rows are bytes, an image is words */
   uint32_t *row = (uint32_t*)user + y * W;
   unsigned x;
   for (x = 0; x < W; x++, px += 4)
      row[x] = (uint32_t)px[0]         | ((uint32_t)px[1] <<  8)
             | ((uint32_t)px[2] << 16) | ((uint32_t)px[3] << 24);
}

static bool rows_finish(void *user, uint32_t **pixels, unsigned *w, unsigned *h)
{
   (void)user;
   *pixels = NULL;
   *w = W;
   *h = H;
   return true;
}

static unsigned rows_declined;

static bool rows_decline(void *user, uint32_t **pixels, unsigned *w, unsigned *h)
{
   rows_declined++;
   rows_finish(user, pixels, w, h);
   return false;
}

static void rows_release(void *user)
{
   (void)user;
}

/* Loads capped through image_texture_downscale_sink, from a buffer and
 * from a file, give what the whole load plus image_texture_scale does:
 * caps that box exactly, box then sinc, and sinc alone */
static void check_capped(const uint8_t *png, size_t len)
{
   static const unsigned caps[] = { 0, 7, 10, 12, 16, 20, 23, 24, 40 };
   const char *path = "image_loader_capped.png";
   image_texture_request_t req;
   unsigned i;
   int rgba;
   FILE *f;

   if (!(f = fopen(path, "wb")))
      return;
   fwrite(png, 1, len, f);
   fclose(f);
   for (rgba = 0; rgba < 2; rgba++)
      for (i = 0; i < sizeof(caps) / sizeof(caps[0]); i++)
      {
         struct texture_image ref, buf, file;
         bool ok;
         memset(&req, 0, sizeof(req));
         req.rgba = rgba != 0;
         memset(&ref, 0, sizeof(ref));
         memset(&buf, 0, sizeof(buf));
         memset(&file, 0, sizeof(file));
         ok = image_texture_load_buffer_request(&ref, IMAGE_TYPE_PNG, png,
                  len, &req, NULL, NULL)
            && image_texture_load_buffer_sink(NULL, NULL, &buf,
                  IMAGE_TYPE_PNG, png, len, &req, caps[i],
                  &image_texture_downscale_sink)
            && image_texture_load_request_sink(&file, path, &req, caps[i],
                  &image_texture_downscale_sink);
         if (ok && !i)
         {
            static uint32_t dst[W * H];
            struct texture_image result;
            struct image_row_sink_context ctx = {
               { NULL, rows_put, rows_finish, rows_release }, rows_begin, dst
            };
            memset(&result, 0, sizeof(result));
            CHECK(image_texture_load_request_sink(&result, path, &req, 1,
                     &ctx.sink) && !result.pixels && result.width == W
                  && result.height == H && !memcmp(dst, ref.pixels, sizeof(dst)),
                  "external rows match the whole decode in either channel order");
            image_texture_free(&result);
            ctx.sink.finish = rows_decline;
            rows_declined = 0;
            memset(&result, 0, sizeof(result));
            CHECK(image_texture_load_buffer_sink(NULL, NULL, &result,
                     IMAGE_TYPE_PNG, png, len, &req, 1, &ctx.sink)
                  && rows_declined == 1 && result.pixels
                  && result.width == W && result.height == H
                  && !memcmp(result.pixels, ref.pixels, sizeof(dst)),
                  "declined row finish retries with a full decode");
            image_texture_free(&result);
         }
         image_texture_scale(&ref,  0, caps[i]);
         image_texture_scale(&buf,  0, caps[i]);
         image_texture_scale(&file, 0, caps[i]);
         CHECK(ok
               && buf.width  == ref.width  && buf.height  == ref.height
               && file.width == ref.width  && file.height == ref.height
               && !memcmp(buf.pixels, ref.pixels,
                  (size_t)ref.width * ref.height * 4)
               && !memcmp(file.pixels, ref.pixels,
                  (size_t)ref.width * ref.height * 4),
               "a capped load is the whole load scaled to the cap");
         image_texture_free(&ref);
         image_texture_free(&buf);
         image_texture_free(&file);
      }
   remove(path);
}

static void exif16(uint8_t *p, unsigned value, int le)
{
   p[le ? 0 : 1] = (uint8_t)value; p[le ? 1 : 0] = (uint8_t)(value >> 8);
}

static void exif32(uint8_t *p, unsigned value, int le)
{
   unsigned i;
   for (i = 0; i < 4; i++) p[le ? i : 3 - i] = (uint8_t)(value >> (i * 8));
}

static uint8_t *tag_orientation(const uint8_t *source, size_t len, int jpeg,
      unsigned orientation, int le, unsigned malformed, size_t *size)
{
   uint8_t metadata[32], *out;
   memset(metadata, 0, sizeof(metadata)); memcpy(metadata, "Exif\0\0", 6);
   metadata[6] = metadata[7] = le ? 'I' : 'M';
   exif16(metadata + 8, 42, le); exif32(metadata + 10, 8, le);
   exif16(metadata + 14, 1, le); exif16(metadata + 16, 0x112, le);
   exif16(metadata + 18, 3, le); exif32(metadata + 20, 1, le);
   exif16(metadata + 24, orientation, le);
   switch (malformed)
   {
      case 1: exif32(metadata + 10, 0xFFFFFFFFu, le); break;
      case 2: exif16(metadata + 18, 4, le); break;
      case 3: exif32(metadata + 20, 2, le); break;
      case 4: exif16(metadata + 14, 65535, le); break;
      case 5: metadata[6] = 'Z'; break;
   }
   *size = len + (jpeg ? 36 : 40);
   out = (uint8_t*)malloc(*size); if (!out) exit(2);
   if (jpeg)
   {
      memcpy(out, source, 2); out[2] = 255; out[3] = 225;
      out[4] = 0; out[5] = 34; memcpy(out + 6, metadata, 32);
      memcpy(out + 38, source + 2, len - 2);
   }
   else
   {
      memcpy(out, source, len); exif32(out + 4, (unsigned)*size - 8, 1);
      if (len >= 30 && !memcmp(out + 12, "VP8X", 4)) out[20] |= 8;
      memcpy(out + len, "EXIF", 4); exif32(out + len + 4, 32, 1);
      memcpy(out + len + 8, metadata, 32);
   }
   return out;
}

/* Destination-to-source table, independent of the forward permutation. */
static size_t orientation_source(unsigned x, unsigned y, unsigned w, unsigned h, unsigned ori)
{
   unsigned sx = x, sy = y;
   switch (ori)
   {
      case 2: sx = w - 1 - x; break;
      case 3: sx = w - 1 - x; sy = h - 1 - y; break;
      case 4: sy = h - 1 - y; break;
      case 5: sx = y; sy = x; break;
      case 6: sx = y; sy = h - 1 - x; break;
      case 7: sx = w - 1 - y; sy = h - 1 - x; break;
      case 8: sx = w - 1 - y; sy = x; break;
   }
   return (size_t)sy * w + sx;
}

static int orientation_matches(const struct texture_image *got, const struct texture_image *ref, unsigned ori)
{
   unsigned x, y, w = ori >= 5 ? ref->height : ref->width, h = ori >= 5 ? ref->width : ref->height;
   if (got->width != w || got->height != h || !got->pixels) return 0;
   for (y = 0; y < h; y++) for (x = 0; x < w; x++)
      if (got->pixels[(size_t)y * w + x] != ref->pixels[orientation_source(x, y, ref->width, ref->height, ori)]) return 0;
   return 1;
}

static void test_orientation(void)
{
   static const uint8_t *sources[] = {jpg_rgb, jpg_prog, webp_lossy_p3, webp_lossless_p3};
   static const size_t lengths[] = {sizeof(jpg_rgb), sizeof(jpg_prog), sizeof(webp_lossy_p3), sizeof(webp_lossless_p3)};
   unsigned f, order, ori, le, malformed, cap, bad = 0;
   for (f = 0; f < 4; f++) for (order = 0; order < 2; order++) for (cap = 0; cap < 2; cap++)
   {
      struct texture_image ref;
      image_texture_request_t req;
      memset(&req, 0, sizeof(req)); memset(&ref, 0, sizeof(ref)); req.rgba = order != 0;
      if (!image_texture_load_buffer_sink(NULL, NULL, &ref, f < 2 ? IMAGE_TYPE_JPEG : IMAGE_TYPE_WEBP,
               sources[f], lengths[f], &req, cap ? 13 : 0,
               cap ? &image_texture_downscale_sink : NULL)) { bad++; continue; }
      for (ori = 1; ori <= 8; ori++) for (le = 0; le < 2; le++)
      {
         size_t size;
         uint8_t *tagged = tag_orientation(sources[f], lengths[f], f < 2, ori, le, 0, &size);
         struct texture_image got;
         memset(&got, 0, sizeof(got));
         if (!image_texture_load_buffer_sink(NULL, NULL, &got, f < 2 ? IMAGE_TYPE_JPEG : IMAGE_TYPE_WEBP,
                  tagged, size, &req, cap ? 13 : 0, cap ? &image_texture_downscale_sink : NULL)
               || !orientation_matches(&got, &ref, ori)) bad++;
         image_texture_free(&got); free(tagged);
      }
      for (malformed = 0; malformed < 6; malformed++)
      {
         size_t size;
         uint8_t *tagged = tag_orientation(sources[f], lengths[f], f < 2, malformed ? 6 : 9, 1, malformed, &size);
         struct texture_image got;
         memset(&got, 0, sizeof(got));
         if (!image_texture_load_buffer_sink(NULL, NULL, &got, f < 2 ? IMAGE_TYPE_JPEG : IMAGE_TYPE_WEBP,
                  tagged, size, &req, cap ? 13 : 0, cap ? &image_texture_downscale_sink : NULL)
               || !orientation_matches(&got, &ref, 1)) bad++;
         image_texture_free(&got); free(tagged);
      }
      image_texture_free(&ref);
   }
   for (f = 0; f < 4; f++)
   {
      size_t size, avail;
      uint8_t *tagged = tag_orientation(sources[f], lengths[f], f < 2, 6, 1, 0, &size);
      image_texture_request_t req;
      struct texture_image ref, got;
      image_loader_t *loader;
      enum image_loader_state status;
      memset(&req, 0, sizeof(req)); memset(&ref, 0, sizeof(ref)); memset(&got, 0, sizeof(got));
      if (!image_texture_load_buffer_request(&ref, f < 2 ? IMAGE_TYPE_JPEG : IMAGE_TYPE_WEBP,
               sources[f], lengths[f], &req, NULL, NULL)) { bad++; free(tagged); continue; }
      loader = image_loader_new(f < 2 ? IMAGE_TYPE_JPEG : IMAGE_TYPE_WEBP, &req);
      for (avail = 1; avail < size; avail++)
         if (image_loader_ready(f < 2 ? IMAGE_TYPE_JPEG : IMAGE_TYPE_WEBP, tagged, avail)) break;
      if (!loader || !image_loader_start(loader, tagged, size, avail)) bad++;
      else
      {
         status = IMAGE_LOADER_WAIT;
         for (; avail <= size; avail++)
         {
            image_loader_set_avail(loader, avail);
            do { status = image_loader_step(loader, NULL, 0); } while (status == IMAGE_LOADER_RUNNING);
            if (status == IMAGE_LOADER_ERROR || status == IMAGE_LOADER_DONE) break;
         }
         if (status != IMAGE_LOADER_DONE || !image_loader_finish(loader, &got)
               || !orientation_matches(&got, &ref, 6)) bad++;
      }
      image_loader_free(loader); image_texture_free(&got); image_texture_free(&ref); free(tagged);
   }
   {
      size_t size, at = 0;
      uint8_t *tagged = tag_orientation(jpg_rgb, sizeof(jpg_rgb), 1, 8, 0, 0, &size);
      uint8_t *many = (uint8_t*)malloc(size + 160);
      unsigned marker, ori = 0;
      struct texture_image ref, got;
      image_texture_request_t req;
      int scan;
      memcpy(many, tagged, 2);
      for (marker = 0; marker < 40; marker++) { many[2 + marker * 4] = 255; many[3 + marker * 4] = 254; many[4 + marker * 4] = 0; many[5 + marker * 4] = 2; }
      memcpy(many + 162, tagged + 2, size - 2);
      scan = image_orientation_scan(tagged, size, 12, 1, &at, &ori);
      if (scan != -1 || ori) bad++;
      do { scan = image_orientation_scan(tagged, size, size, 1, &at, &ori); } while (!scan);
      if (scan != 1 || ori != 8) bad++;
      memset(&ref, 0, sizeof(ref)); memset(&got, 0, sizeof(got)); memset(&req, 0, sizeof(req));
      if (!image_texture_load_buffer_request(&ref, IMAGE_TYPE_JPEG, jpg_rgb, sizeof(jpg_rgb), &req, NULL, NULL)
            || !image_texture_load_buffer_request(&got, IMAGE_TYPE_JPEG, many, size + 160, &req, NULL, NULL)
            || !orientation_matches(&got, &ref, 8)) bad++;
      image_texture_free(&ref); image_texture_free(&got); free(many); free(tagged);
   }
   CHECK(!bad, "JPEG/WebP orientation: eight transforms, endian variants, row sinks and malformed metadata");
   {
      unsigned w = 257, h = 263, x, y, steps = 0;
      uint32_t *p = (uint32_t*)malloc((size_t)w * h * 4);
      struct image_orientation_pixels state;
      int status;
      memset(&state, 0, sizeof(state));
      for (x = 0; x < w * h; x++) p[x] = x;
      do { status = image_orientation_pixels_step(&state, p, &w, &h, 6); steps++; } while (!status);
      bad = status != 1 || steps <= 1 || w != 263 || h != 257;
      for (y = 0; y < h; y++) for (x = 0; x < w; x++) if (p[(size_t)y * w + x] != orientation_source(x, y, 257, 263, 6)) bad++;
      free(p); CHECK(!bad, "orientation permutation resumes a long rectangular cycle across bounded steps");
   }
}

static void test_animation_orientation(void)
{
   unsigned ori, order, frame, bad = 0;
   for (ori = 1; ori <= 8; ori++) for (order = 0; order < 2; order++)
   {
      size_t size;
      uint8_t *tagged = tag_orientation(webp_anim_p3, sizeof(webp_anim_p3), 0, ori, 0, 0, &size);
      rwebp_anim_stream_t *a = rwebp_anim_stream_open(webp_anim_p3, sizeof(webp_anim_p3));
      rwebp_anim_stream_t *b = rwebp_anim_stream_open(tagged, size), *partial;
      unsigned aw, ah, bw, bh;
      int more = 0, ad, bd;
      const uint32_t *ap, *bp;
      partial = rwebp_anim_stream_open_avail(tagged, size, sizeof(webp_anim_p3), &more);
      if (partial || !more) bad++;
      rwebp_anim_stream_close(partial);
      if (!a || !b) { bad++; rwebp_anim_stream_close(a); rwebp_anim_stream_close(b); free(tagged); continue; }
      rwebp_anim_stream_set_argb(a, order); rwebp_anim_stream_set_argb(b, order);
      rwebp_anim_stream_get_info(a, &aw, &ah, NULL, NULL); rwebp_anim_stream_get_info(b, &bw, &bh, NULL, NULL);
      if (bw != (ori >= 5 ? ah : aw) || bh != (ori >= 5 ? aw : ah)) bad++;
      for (frame = 0; frame < 2; frame++)
      {
         while ((ap = rwebp_anim_stream_next(a, &ad)) != NULL)
         {
            struct texture_image ref, got;
            bp = rwebp_anim_stream_next(b, &bd);
            memset(&ref, 0, sizeof(ref)); memset(&got, 0, sizeof(got));
            ref.pixels = (uint32_t*)ap; ref.width = aw; ref.height = ah;
            got.pixels = (uint32_t*)bp; got.width = bw; got.height = bh;
            if (!bp || ad != bd || !orientation_matches(&got, &ref, ori)) bad++;
         }
         if (rwebp_anim_stream_next(b, &bd)) bad++;
         rwebp_anim_stream_rewind(a); rwebp_anim_stream_rewind(b);
      }
      rwebp_anim_stream_close(a); rwebp_anim_stream_close(b); free(tagged);
   }
   CHECK(!bad, "animated WebP orientation preserves canvas composition, frame delays, channel orders and rewind");
}

/* The ten-scan fixture has low luma, chroma and successive refinement
 * scans. Rotate it to exercise the same orientation path as final output. */
static void check_jpeg_previews(bool rgba)
{
   size_t len, avail;
   unsigned count = 0, calls = 0;
   bool valid = true;
   uint8_t *buf = tag_orientation(jpg_prog_p3, sizeof(jpg_prog_p3),
         1, 6, 0, 0, &len);
   struct texture_image ref = {0}, out = {0}, prev = {0};
   image_texture_request_t req = {0};
   enum image_loader_state st = IMAGE_LOADER_ERROR;
   image_loader_t *l;
   req.rgba = rgba;
   l = image_loader_new(IMAGE_TYPE_JPEG, &req);
   image_loader_enable_jpeg_previews(l);
   if (!buf || !l) abort();
   CHECK(image_texture_load_buffer_request(&ref, IMAGE_TYPE_JPEG, buf, len,
            &req, NULL, NULL), "progressive preview reference");
   for (avail = 1; avail < len; avail++)
      if (image_loader_ready(IMAGE_TYPE_JPEG, buf, avail)) break;
   if (image_loader_start(l, buf, len, avail))
      do
      {
         struct texture_image next = {0}, duplicate = {0};
         st = image_loader_step(l, fake_now, fake_now_v + 100000);
         if (image_loader_jpeg_preview(l, &next))
         {
            unsigned d = count == 0 ? 8 : count == 1 ? 4 : 2;
            if (next.width != (ref.width + d - 1) / d
                  || next.height != (ref.height + d - 1) / d
                  || next.supports_rgba != rgba || count >= 4
                  || image_loader_jpeg_preview(l, &duplicate))
               valid = false;
            if (count == 3 && next.width == prev.width && next.height == prev.height
                  && !memcmp(next.pixels, prev.pixels, next.width * next.height * 4))
               valid = false;
            image_texture_free(&duplicate);
            image_texture_free(&prev);
            prev = next;
            count++;
         }
         if (st == IMAGE_LOADER_WAIT && avail < len)
            image_loader_set_avail(l, ++avail);
         else if (st != IMAGE_LOADER_RUNNING)
            break;
      } while (++calls < len * 2);
   CHECK(valid && count == 4, "distinct oriented DC, luma, colour and refinement previews");
   CHECK(st == IMAGE_LOADER_DONE && image_loader_finish(l, &out)
         && out.width == ref.width && out.height == ref.height
         && out.pixels && ref.pixels && !memcmp(out.pixels, ref.pixels,
            (size_t)out.width * out.height * 4),
         "one-byte preview polling preserves final colour-managed pixels");
   image_texture_free(&prev);
   image_texture_free(&ref);
   image_texture_free(&out);
   image_loader_free(l);
   free(buf);
}

struct window_input
{
   const uint8_t *bytes;
   size_t frontier;
};

static int64_t window_read(void *ud, uint64_t off, uint8_t *dst, size_t n)
{
   struct window_input *input = (struct window_input*)ud;
   input->frontier = (size_t)off + n;
   memcpy(dst, input->bytes + off, n);
   return (int64_t)n;
}

static void check_gif_window(void)
{
   static const uint8_t gif[] = {
      'G','I','F','8','9','a', 1,0,1,0,128,0,0, 0,0,0,255,255,255,
      44,0,0,0,0,1,0,1,0,0, 2,2,68,1,0,59
   };
   size_t len = 327680;
   uint8_t *data = (uint8_t*)calloc(len, 1);
   struct window_input input = {data, 0};
   data_transfer_t *dt = data_transfer_open_window_reader(len, 0, window_read, &input);
   image_loader_t *l = image_loader_new(IMAGE_TYPE_GIF, NULL);
   struct texture_image img = {0};
   size_t i, at = sizeof(gif) - 5;
   enum image_loader_state st;
   if (!data) exit(2);
   memcpy(data, gif, at);
   /* 512 sub-blocks of packed clear codes span two refills. */
   for (i = 0; i < 512; i++)
   {
      unsigned j;
      data[at++] = 255;
      for (j = 0; j < 85; j++)
      {
         data[at++] = 0x24;
         data[at++] = 0x49;
         data[at++] = 0x92;
      }
   }
   memcpy(data + at, gif + sizeof(gif) - 5, 5);
   st = image_loader_step_window(l, dt, NULL, 0);
   CHECK(st == IMAGE_LOADER_RUNNING && (!data_transfer_window_is_reserved(dt)
         || data_transfer_window_resident(dt) < input.frontier),
         "GIF releases compressed input inside the first image");
   while (st == IMAGE_LOADER_RUNNING)
      st = image_loader_step_window(l, dt, NULL, 0);
   CHECK(st == IMAGE_LOADER_DONE
         && input.frontier < len && image_loader_finish(l, &img)
         && img.width == 1 && img.height == 1, "GIF still skips the remaining file");
   image_loader_free(l);
   data_transfer_free(dt);
   image_texture_free(&img);
   free(data);
}

static void check_still_window(enum image_type_enum type, const uint8_t *data,
      size_t len, const uint8_t *src, size_t size)
{
   unsigned steps = 0;
   bool released = false;
   struct window_input input = {data, 0};
   data_transfer_t *dt = data_transfer_open_window_reader(len, 0, window_read, &input);
   image_loader_t *l = image_loader_new(type, NULL);
   struct image_row_sink sink = image_texture_downscale_sink;
   struct texture_image img = {0}, ref = {0};
   enum image_loader_state st;
   CHECK(image_texture_load_buffer_request(&ref, type, src, size, NULL, NULL, NULL),
         "whole still reference");
   rows_declined = 0;
   sink.finish = rows_decline;
   image_loader_set_row_sink(l, 8, &sink);
   do
   {
      st = image_loader_step_window(l, dt, fake_now, fake_now_v + 1);
      if (!rows_declined && ((type == IMAGE_TYPE_WEBP && data != src) || input.frontier < len)
            && data_transfer_window_resident(dt) < input.frontier)
         released = true;
   } while (st == IMAGE_LOADER_RUNNING && ++steps < 10000);
   CHECK(!data_transfer_window_is_reserved(dt) || released,
         "still releases input before sink replay");
   CHECK(st == IMAGE_LOADER_DONE
         && rows_declined == 1 && image_loader_finish(l, &img)
         && img.width == ref.width && img.height == ref.height
         && ref.pixels && img.pixels
         && !memcmp(ref.pixels, img.pixels, (size_t)img.width * img.height * 4),
         "window replay preserves still pixels");
   image_loader_free(l);
   data_transfer_free(dt);
   image_texture_free(&ref);
   image_texture_free(&img);
}

struct webp_rows_test
{
   unsigned sizes, rows, width, height;
   uint8_t *pixels;
};

static bool webp_size(void *ud, unsigned w, unsigned h)
{
   struct webp_rows_test *t = (struct webp_rows_test*)ud;
   t->sizes++;
   return w == t->width && h == t->height;
}

static void webp_row(void *ud, unsigned y, const uint8_t *row)
{
   struct webp_rows_test *t = (struct webp_rows_test*)ud;
   if (y != t->rows || y >= t->height) return;
#ifdef MSB_FIRST
   {
      size_t i;
      for (i = 0; i < (size_t)t->width * 4; i++)
         t->pixels[(size_t)y * t->width * 4 + i] = row[i ^ 3];
   }
#else
   memcpy(t->pixels + (size_t)y * t->width * 4, row, (size_t)t->width * 4);
#endif
   t->rows++;
}

static void check_webp_prefix(const uint8_t *src, size_t len, size_t step)
{
   struct texture_image ref = {0};
   unsigned mode;
   if (!image_texture_load_buffer_request(&ref, IMAGE_TYPE_WEBP, src, len, NULL, NULL, NULL))
   {
      CHECK(false, "WebP reference");
      return;
   }
   for (mode = 0; mode < 2; mode++)
   {
      rwebp_t *r = rwebp_alloc();
      size_t at = 0, released = 0, bytes = (size_t)ref.width * ref.height * 4;
      uint8_t *data = (uint8_t*)calloc(len, 1);
      void *out = NULL;
      unsigned w = 0, h = 0;
      int rc = IMAGE_PROCESS_WAIT;
      bool early = false;
      struct webp_rows_test t = {0, 0, ref.width, ref.height, NULL};
      struct rwebp_rows rows = {webp_size, webp_row, &t};
      t.pixels = (uint8_t*)malloc(bytes);
      if (!data || !r || !t.pixels) exit(2);
      rwebp_set_buf_ptr(r, data, len);
      if (mode) rwebp_set_rows(r, &rows);
      while (at < len && rc == IMAGE_PROCESS_WAIT)
      {
         size_t n = len - at < step ? len - at : step;
         size_t off;
         memcpy(data + at, src + at, n);
         at += n;
         rwebp_set_avail(r, at);
         do
            rc = rwebp_process_image(r, &out, len, &w, &h, false);
         while (rc == IMAGE_PROCESS_NEXT);
         if (rc != IMAGE_PROCESS_WAIT) break;
         if (t.rows && at < len) early = true;
         off = rwebp_still_consumed(r);
         if (off < released || off > at || out) break;
         memset(data + released, 0xa5, off - released);
         released = off;
      }
      if (mode && len > 65536)
         CHECK(early, "WebP emits rows before the final refill");
      CHECK(rc == IMAGE_PROCESS_END && released && w == ref.width && h == ref.height
            && (mode ? (!out && t.sizes == 1 && t.rows == h) : out != NULL)
            && !memcmp(mode ? t.pixels : out, ref.pixels, bytes),
            "WebP refills preserve whole pixels and streamed rows");
      rwebp_free(r);
      free(out);
      free(t.pixels);
      free(data);
   }
   image_texture_free(&ref);
}

/* Wrap two frames without changing their image subchunks. The second
 * blends over the first. Poison every retired byte between refills. */
static void check_anmf_prefix(const uint8_t *chunks, size_t n,
      unsigned w, unsigned h)
{
   size_t frame = 24 + n, len = 44 + 2 * frame, second = 44 + frame;
   size_t at = second + 8, floor = second, bytes = (size_t)w * h * 4;
   uint8_t *src = (uint8_t*)calloc(len, 1);
   uint8_t *data = (uint8_t*)calloc(len, 1);
   rwebp_anim_stream_t *ref, *s;
   const uint32_t *first, *expected, *got = NULL;
   int i, delay = 0, want = 0;
   bool advanced = false, stable = true;
   if (!src || !data) exit(2);
   memcpy(src, "RIFF", 4);
   exif32(src + 4, (unsigned)len - 8, 1);
   memcpy(src + 8, "WEBPVP8X", 8);
   src[16] = 10;
   src[20] = 18;
   exif32(src + 24, w - 1, 1);
   exif32(src + 27, h - 1, 1);
   memcpy(src + 30, "ANIM", 4);
   src[34] = 6;
   for (i = 0; i < 2; i++)
   {
      uint8_t *p = src + 44 + i * frame;
      memcpy(p, "ANMF", 4);
      exif32(p + 4, (unsigned)n + 16, 1);
      exif32(p + 14, w - 1, 1);
      exif32(p + 17, h - 1, 1);
      p[20] = (uint8_t)(30 + i);
      memcpy(p + 24, chunks, n);
   }
   memcpy(data, src, at);
   ref = rwebp_anim_stream_open(src, len);
   s = rwebp_anim_stream_open_avail(data, len, at, NULL);
   first = rwebp_anim_stream_next(s, &delay);
   expected = rwebp_anim_stream_next(ref, &want);
   CHECK(first && expected && delay == want && !memcmp(first, expected, bytes),
         "ANMF first frame matches");
   while (at < len && !got)
   {
      size_t lo, hi;
      size_t add = len - at < 4093 ? len - at : 4093;
      memcpy(data + at, src + at, add);
      at += add;
      rwebp_anim_stream_set_avail(s, at);
      got = rwebp_anim_stream_next(s, &delay);
      if (got) break;
      rwebp_anim_stream_next_span(s, &lo, &hi);
      if (!rwebp_anim_stream_waiting(s) || lo < floor || lo > at
            || hi != len || lo != rwebp_anim_stream_consumed(s)
            || !first || !expected || memcmp(first, expected, bytes))
      {
         stable = false;
         break;
      }
      if (lo > second + 24) advanced = true;
      memset(data + floor, 0xa5, lo - floor);
      floor = lo;
   }
   expected = rwebp_anim_stream_next(ref, &want);
   CHECK(stable && advanced && at == len && !rwebp_anim_stream_waiting(s)
         && got && expected && delay == want && !memcmp(got, expected, bytes),
         "ANMF releases input while preserving canvas, blend and delay");
   CHECK(!rwebp_anim_stream_next(s, NULL) && !rwebp_anim_stream_waiting(s),
         "ANMF end is distinct from a refill");
   memcpy(data, src, len);
   rwebp_anim_stream_rewind(s);
   rwebp_anim_stream_set_avail(s, second + n - 128);
   CHECK(rwebp_anim_stream_next(s, NULL) && !rwebp_anim_stream_next(s, NULL)
         && rwebp_anim_stream_waiting(s), "ANMF pauses before rewind");
   rwebp_anim_stream_rewind(s);
   rwebp_anim_stream_set_avail(s, len);
   first = rwebp_anim_stream_next(s, NULL);
   got = rwebp_anim_stream_next(s, &delay);
   CHECK(first && got && expected && delay == want && !memcmp(got, expected, bytes),
         "ANMF rewind drops partial decode state");
   if (!memcmp(chunks, "VP8 ", 4))
   {
      uint32_t *slot = (uint32_t*)malloc(bytes);
      uint32_t *replacement = (uint32_t*)malloc(bytes);
      if (!slot || !replacement) exit(2);
      for (i = 0; i < 2; i++)
      {
         size_t consumed, j;
         memset(slot, 0x5a, bytes);
         memcpy(data, src, len);
         rwebp_anim_stream_rewind(s);
         rwebp_anim_stream_set_avail(s, len - 65536);
         CHECK(rwebp_anim_stream_set_output_stride(s, NULL, 0)
               && rwebp_anim_stream_next(s, NULL)
               && rwebp_anim_stream_set_output_stride(s, slot, w),
               "ANMF accepts a lend for a partial opaque frame");
         CHECK(!rwebp_anim_stream_next(s, NULL) && rwebp_anim_stream_waiting(s),
               "ANMF pauses with a lend");
         consumed = rwebp_anim_stream_consumed(s);
         CHECK(consumed > second + 24 && consumed <= len - 65536,
               "ANMF retires bytes before publishing a lend");
         if (consumed > len - 65536) break;
         memset(data, 0xa5, consumed);
         CHECK(rwebp_anim_stream_set_output_stride(s, i ? NULL : replacement, w),
               "ANMF replaces or withdraws a lend while paused");
         rwebp_anim_stream_set_avail(s, len);
         got = rwebp_anim_stream_next(s, &delay);
         for (j = 0; j < bytes / 4 && slot[j] == 0x5a5a5a5au; j++) {}
         CHECK(j == bytes / 4 && got && got != slot && (i || got == replacement)
               && expected && delay == want && !memcmp(got, expected, bytes),
               "ANMF writes only the final destination");
      }
      free(slot);
      free(replacement);
   }
   memcpy(data, src, len);
   rwebp_anim_stream_rewind(s);
   rwebp_anim_stream_set_avail(s, len - 65536);
   CHECK(rwebp_anim_stream_next(s, NULL) && !rwebp_anim_stream_next(s, NULL)
         && rwebp_anim_stream_waiting(s), "ANMF pauses before changing order");
   rwebp_anim_stream_set_avail(s, second + 8);
   CHECK(!rwebp_anim_stream_next(s, NULL) && rwebp_anim_stream_waiting(s),
         "ANMF respects a lowered input bound");
   rwebp_anim_stream_set_argb(s, 1);
   rwebp_anim_stream_rewind(ref);
   rwebp_anim_stream_set_argb(ref, 1);
   rwebp_anim_stream_next(ref, NULL);
   expected = rwebp_anim_stream_next(ref, &want);
   rwebp_anim_stream_set_avail(s, len);
   got = rwebp_anim_stream_next(s, &delay);
   CHECK(got && expected && delay == want && !memcmp(got, expected, bytes),
         "ANMF resumes in the changed canvas order");
   rwebp_anim_stream_close(s);
   rwebp_anim_stream_close(ref);
   free(data);
   free(src);
}

static void check_vp8_window(void)
{
   /* A key frame with eight token partitions. Keep the final partition
    * long enough to cross a refill after the first seven rows. */
   size_t alpha = 512 * 384, start = 48 + alpha;
   size_t first = 4096, table = start + 10 + first;
   size_t len = table + 21 + 7 * 2048 + 131072;
   uint8_t *data = (uint8_t*)calloc(len + 1, 1);
   size_t i;
   if (!data) exit(2);
   memcpy(data, "RIFF", 4);
   exif32(data + 4, (unsigned)len + 1 - 8, 1);
   memcpy(data + 8, "WEBPVP8X", 8);
   data[16] = 10;
   data[20] = 16;
   exif32(data + 24, 511, 1);
   exif32(data + 27, 383, 1);
   memcpy(data + 30, "ALPH", 4);
   exif32(data + 34, (unsigned)alpha + 1, 1);
   for (i = 0; i < alpha; i++) data[39 + i] = (uint8_t)(i * 73 + i / 512);
   memcpy(data + start - 8, "VP8 ", 4);
   exif32(data + start - 4, (unsigned)(len - start), 1);
   exif32(data + start, ((unsigned)first << 5) | 16, 1);
   data[start + 3] = 0x9d;
   data[start + 4] = 1;
   data[start + 5] = 0x2a;
   exif32(data + start + 6, 512u | (384u << 16), 1);
   data[start + 11] = 3; /* log2 partition count after 14 zero bits */
   for (i = 0; i < 7; i++) data[table + 3 * i + 1] = 8;
   {
      rvp8_dec dec = {0};
      CHECK(rvp8_begin_prefix(data + start, len - start, table + 20 - start,
               &dec, 0) == 1, "VP8 waits for the full partition table");
      CHECK(rvp8_begin_prefix(data + start, len - start, table + 21 - start,
               &dec, 0) == 0 && dec.num_parts == 8,
            "VP8 initializes eight readers before token data arrives");
      rvp8_abort(&dec);
   }
   check_anmf_prefix(data + 30, len + 1 - 30, 512, 384);
   check_anmf_prefix(data + start - 8, len + 1 - (start - 8), 512, 384);
   check_webp_prefix(data, len + 1, 4093);
   check_still_window(IMAGE_TYPE_WEBP, data, len + 1, data, len + 1);
   free(data);
}

static void check_vp8l_window(void)
{
   /* Two green literals (0 and 255), fixed red/blue/alpha and distance.
    * 38 tree bits followed by one bit per pixel. Exceed the row ring. */
   static const uint8_t trees[] = {0x98, 0xff, 0x88, 0xfe, 0x07};
   size_t i, len = 30 + 2048 * 1024 / 8;
   uint8_t *data = (uint8_t*)calloc(len, 1);
   if (!data) exit(2);
   memcpy(data, "RIFF", 4);
   exif32(data + 4, (unsigned)len - 8, 1);
   memcpy(data + 8, "WEBPVP8L", 8);
   exif32(data + 16, (unsigned)len - 20, 1);
   data[20] = 0x2f;
   exif32(data + 21, 2047u | (1023u << 14), 1);
   memcpy(data + 25, trees, sizeof(trees));
   for (i = 30; i < len; i++) data[i] = (uint8_t)(i * 73 + i / 513);
   check_anmf_prefix(data + 12, len - 12, 2048, 1024);
   check_webp_prefix(data, len, 4093);
   check_still_window(IMAGE_TYPE_WEBP, data, len, data, len);
   free(data);
}

static void check_webp_window(const uint8_t *src, size_t size)
{
   /* Place the profile and image beyond two reclaimable pages. */
   size_t pad = 131072, len = size + pad;
   uint8_t *data = (uint8_t*)calloc(len, 1);
   if (!data) exit(2);
   memcpy(data, src, 30);
   exif32(data + 4, (unsigned)len - 8, 1);
   memcpy(data + 30, "JUNK", 4);
   exif32(data + 34, (unsigned)pad - 8, 1);
   memcpy(data + 30 + pad, src + 30, size - 30);
   check_still_window(IMAGE_TYPE_WEBP, data, len, src, size);
   free(data);
}

static void check_raster_window(bool bmp, bool indexed)
{
   size_t header = bmp ? 54 : indexed ? 18 + 3 * 32768 : 18;
   size_t len = header + 512 * 384 * (indexed ? 2 : 3);
   uint8_t *data = (uint8_t*)calloc(len, 1);
   size_t i;
   enum image_type_enum type = bmp ? IMAGE_TYPE_BMP : IMAGE_TYPE_TGA;
   if (!data) exit(2);
   if (bmp)
   {
      memcpy(data, "BM", 2);
      exif32(data + 2, (unsigned)len, 1);
      data[10] = 54;
      data[14] = 40;
      exif32(data + 18, 512, 1);
      exif32(data + 22, 384, 1);
      data[26] = 1;
      data[28] = 24;
   }
   else
   {
      data[1] = indexed;
      data[2] = indexed ? 1 : 2;
      if (indexed)
      {
         data[6] = 128;
         data[7] = 24;
      }
      exif32(data + 12, 512 + (384u << 16), 1);
      data[16] = indexed ? 16 : 24;
   }
   for (i = indexed ? 18 : header; i < len; i++)
      data[i] = (uint8_t)((i * 73 + i / 513) & (indexed ? 127 : 255));
   check_still_window(type, data, len, data, len);
   free(data);
}

static void check_png_window(bool apng)
{
   size_t len;
   unsigned steps = 0;
   bool released = false;
   uint8_t *png = make_png_size(&len, apng, 513, 385, apng ? 8192 : 1048576, 3);
   struct window_input input = {png, 0};
   data_transfer_t *dt = data_transfer_open_window_reader(len, 0, window_read, &input);
   image_loader_t *l = image_loader_new(IMAGE_TYPE_PNG, NULL);
   struct image_row_sink sink = image_texture_downscale_sink;
   struct texture_image img = {0}, ref = {0};
   enum image_loader_state st;
   CHECK(image_texture_load_buffer(&ref, IMAGE_TYPE_PNG, png, len),
         "whole PNG reference");
   rows_declined = 0;
   sink.finish = rows_decline;
   image_loader_set_row_sink(l, 32, &sink);
   do
   {
      st = image_loader_step_window(l, dt, fake_now, fake_now_v + 2000);
      if (!rows_declined && input.frontier < len
            && data_transfer_window_resident(dt) < input.frontier)
         released = true;
   } while (st == IMAGE_LOADER_RUNNING && ++steps < 10000);
   CHECK(!data_transfer_window_is_reserved(dt) || released,
         "PNG releases compressed input before the final refill");
   CHECK(st == IMAGE_LOADER_DONE && image_loader_png_probe(l) == (int)apng
         && rows_declined == 1 && image_loader_finish(l, &img)
         && img.width == ref.width && img.height == ref.height
         && ref.pixels && img.pixels
         && !memcmp(ref.pixels, img.pixels, (size_t)img.width * img.height * 4),
         "window replay preserves PNG pixels and animation verdict");
   image_loader_free(l);
   data_transfer_free(dt);
   image_texture_free(&ref);
   image_texture_free(&img);
   free(png);
}

enum { JPEG_W = 513, JPEG_H = 385 };

enum jpeg_test_mode { TEST_PROGRESSIVE, TEST_BASELINE, TEST_GREY };

static void grey_block(void *ud, unsigned c, unsigned x, unsigned y, uint8_t *px)
{
   unsigned i;
   (void)c;
   for (i = 0; i < 64; i++)
   {
      unsigned col = x + i % 8, row = y + i / 8;
      if (row >= JPEG_H) row = JPEG_H - 1;
      if (col >= JPEG_W) col = JPEG_W - 1;
      px[i] = ((const uint8_t*)ud)[row * JPEG_W + col];
   }
}

static bool near_word(uint32_t got, uint32_t want)
{
   unsigned i;
   for (i = 0; i < 32; i += 8)
   {
      int d = (int)((got >> i) & 0xff) - (int)((want >> i) & 0xff);
      if (d < -3 || d > 3)
         return false;
   }
   return true;
}

/* A JPEG of one colour gives the same words whole and capped, in either
 * channel order, whatever the host's byte order */
static void check_jpeg_words(void)
{
   /* 0x32, 0xC8, 0x64 as Y, Cb and Cr */
   static uint8_t y[64 * 64], cb[32 * 64], cr[32 * 64];
   size_t cap   = rjpeg_encode_bound(64, 64), n;
   uint8_t *buf = (uint8_t*)malloc(cap);
   rjpeg_encoder_t e;
   int kind, rgba;
   if (!buf) abort();
   memset(y, 144, sizeof(y));
   memset(cb, 103, sizeof(cb));
   memset(cr, 61, sizeof(cr));
   rjpeg_encoder_init(&e, 95);
   for (kind = 0; kind < 3; kind++)
   {
      if (kind == 2)
      {
         struct rjpeg_encode_source grey = {0};
         static uint8_t flat[JPEG_W * JPEG_H];
         memset(flat, 0x70, sizeof(flat));
         grey.block = grey_block;
         grey.user  = flat;
         grey.grey  = 1;
         n = rjpeg_encode_blocks(&e, buf, cap, 64, 64, &grey);
      }
      else
         n = (kind ? rjpeg_encode_progressive : rjpeg_encode)(&e, buf, cap,
               64, 64, RJPEG_ENCODE_422, y, 64, cb, 32, cr, 32);
      for (rgba = 0; rgba < 2; rgba++)
      {
         struct texture_image whole = {0}, capped = {0};
         image_texture_request_t req = {0};
         uint32_t want = kind == 2 ? 0xff707070u
               : rgba ? 0xff64c832u : 0xff32c864u;
         req.rgba = rgba != 0;
         CHECK(n && image_texture_load_buffer_request(&whole,
                  IMAGE_TYPE_JPEG, buf, n, &req, NULL, NULL)
               && near_word(whole.pixels[70], want), "JPEG words, whole");
         CHECK(n && image_texture_load_buffer_sink(NULL, NULL, &capped,
                  IMAGE_TYPE_JPEG, buf, n, &req, 16,
                  &image_texture_downscale_sink) && capped.width == 16
               && near_word(capped.pixels[5], want), "JPEG words, capped");
         image_texture_free(&whole);
         image_texture_free(&capped);
      }
   }
   free(buf);
}

static void check_jpeg_window(enum jpeg_test_mode mode, bool profile)
{
   struct window_input input = {0};
   size_t extra = profile ? sizeof(jpg_rgb_p3_split) - sizeof(jpg_rgb) : 0;
   size_t cap = rjpeg_encode_bound(JPEG_W, JPEG_H), n, i;
   uint8_t *buf = (uint8_t*)malloc(cap);
   uint8_t *src = (uint8_t*)malloc(JPEG_W * JPEG_H);
   rjpeg_encoder_t e;
   unsigned seed = 1, steps = 0;
   struct texture_image ref = {0}, out = {0}, preview = {0};
   struct image_row_sink sink = image_texture_downscale_sink;
   image_texture_request_t req = {0};
   image_loader_t *l;
   enum image_loader_state st;
   data_transfer_t *dt;
   bool released = false;
   if (!src || !buf) abort();
   for (i = 0; i < JPEG_W * JPEG_H; i++)
   {
      seed = seed * 1664525u + 1013904223u;
      src[i] = seed >> 24;
   }
   rjpeg_encoder_init(&e, 92);
   if (mode == TEST_GREY)
   {
      struct rjpeg_encode_source blocks = {0};
      blocks.block = grey_block;
      blocks.user = src;
      blocks.grey = 1;
      blocks.restart_interval = 17;
      n = rjpeg_encode_blocks(&e, buf, cap, JPEG_W, JPEG_H, &blocks);
   }
   else
      n = (mode == TEST_PROGRESSIVE ? rjpeg_encode_progressive : rjpeg_encode)(
            &e, buf + extra, cap - extra, JPEG_W, JPEG_H,
            RJPEG_ENCODE_420, src, JPEG_W, src, JPEG_W, src, JPEG_W);
   if (extra && n)
   {
      CHECK(image_texture_load_buffer(&out, IMAGE_TYPE_JPEG, buf + extra, n),
            "untagged comparison image");
      /* Insert the three out-of-order APP2 segments after SOI. */
      memcpy(buf, jpg_rgb_p3_split, 2);
      memcpy(buf + 2, jpg_rgb_p3_split + 20, extra);
      n += extra;
   }
   CHECK(n > 131072 && image_texture_load_buffer(&ref, IMAGE_TYPE_JPEG, buf, n),
         "JPEG reference spans multiple refills");
   if (extra)
   {
      CHECK(ref.pixels && out.pixels && memcmp(ref.pixels, out.pixels, JPEG_W * JPEG_H * 4),
            "split P3 profile changes the reference pixels");
      image_texture_free(&out);
   }
   CHECK(!image_loader_ready(IMAGE_TYPE_PNG, buf, 2)
         && image_loader_ready(IMAGE_TYPE_PNG, buf, n),
         "JPEG with PNG extension waits for its header");
   CHECK(image_texture_load_buffer(&out, IMAGE_TYPE_PNG, buf, n)
         && ref.pixels && out.pixels && out.width == ref.width
         && out.height == ref.height
         && !memcmp(ref.pixels, out.pixels, JPEG_W * JPEG_H * 4),
         "JPEG with PNG extension matches JPEG reference");
   image_texture_free(&out);
   req.jpeg_thumbnail = true;
   req.want_fp16 = req.want_10bit = true;
   for (i = 32; mode == TEST_PROGRESSIVE && i <= 128; i *= 2)
   {
      CHECK(image_texture_load_buffer_sink(NULL, NULL, &out, IMAGE_TYPE_JPEG,
               buf, n, &req, (unsigned)i, &image_texture_downscale_sink)
            && out.pixels && out.width == i && out.height == 3*i/4
            && !out.pix10 && !out.fp16, "compact JPEG feeds capped rows on HDR displays");
      image_texture_free(&out);
   }
   l = image_loader_new(IMAGE_TYPE_JPEG, &req);
   input.bytes = buf;
   dt = data_transfer_open_window_reader(n, 0, window_read, &input);
   rows_declined = 0;
   sink.finish = rows_decline;
   image_loader_set_row_sink(l, 32, &sink);
   do
   {
      st = image_loader_step_jpeg_window(l, dt, fake_now, fake_now_v + 2000);
      if (!preview.pixels && st == IMAGE_LOADER_RUNNING)
         image_loader_jpeg_preview(l, &preview);
      if ((mode != TEST_PROGRESSIVE || preview.pixels) && !rows_declined
            && input.frontier < n && data_transfer_window_resident(dt) < input.frontier)
         released = true;
   } while (st == IMAGE_LOADER_RUNNING && ++steps < 10000);
   if (mode == TEST_PROGRESSIVE)
      CHECK(preview.pixels && preview.width == 65 && preview.height == 49
            && preview.pixels[0] >> 24 == 0xff,
            "DC preview before final output");
   else
      CHECK(!preview.pixels, "baseline decode has no progressive preview");
   CHECK(!data_transfer_window_is_reserved(dt) || released,
         "JPEG releases input pages before the last refill");
   CHECK(st == IMAGE_LOADER_DONE && image_loader_finish(l, &out)
         && rows_declined == 1 && out.width == JPEG_W && out.height == JPEG_H
         && ref.pixels && out.pixels && !memcmp(ref.pixels, out.pixels, JPEG_W * JPEG_H * 4),
         "window replay after sink decline matches full JPEG decode");
   image_loader_free(l);
   if (mode == TEST_PROGRESSIVE && profile)
   {
      unsigned stages = 0;
      image_texture_free(&out);
      image_texture_free(&preview);
      data_transfer_window_rewind(dt);
      l = image_loader_new(IMAGE_TYPE_JPEG, NULL);
      image_loader_enable_jpeg_previews(l);
      steps = 0;
      do
      {
         st = image_loader_step_jpeg_window(l, dt, fake_now, fake_now_v + 2000);
         if (image_loader_jpeg_preview(l, &preview))
         {
            if (preview.width <= 512 && preview.height <= 512)
               stages++;
            image_texture_free(&preview);
         }
      } while (st == IMAGE_LOADER_RUNNING && ++steps < 10000);
      CHECK(stages == 3 && st == IMAGE_LOADER_DONE && image_loader_finish(l, &out)
            && out.width == JPEG_W && out.height == JPEG_H && out.pixels && ref.pixels
            && !memcmp(out.pixels, ref.pixels, JPEG_W * JPEG_H * 4),
            "windowed DC and AC previews preserve the final profiled image");
      image_loader_free(l);
   }
   data_transfer_free(dt);
   image_texture_free(&ref);
   image_texture_free(&out);
   image_texture_free(&preview);
   free(src);
   free(buf);
}

static bool read_signature(RFILE *file, void *ud)
{
   int *value = (int*)ud;
   *value = filestream_getc(file);
   return true;
}

static bool keep_after_signature(RFILE *file, void *ud)
{
   read_signature(file, ud);
   return false;
}

static void check_bmp_reuse(void)
{
   uint8_t data[78] = { 'B', 'M', 78 };
   rbmp_t *bmp = rbmp_alloc();
   unsigned w, h, i;
   uint32_t *first = NULL;
   data[10] = 54;
   data[14] = 40;
   data[26] = 1;
   data[28] = 24;
   for (i = 0; i < 4; i++)
   {
      struct texture_image ref = {0};
      image_texture_request_t req = {0};
      uint32_t *p;
      unsigned j;
      req.rgba = i & 1;
      data[18] = i == 1 ? 1 : 3;
      exif32(data + 22, i & 1 ? -2 : 2, 1);
      for (j = 54; j < sizeof(data); j++)
         data[j] = (uint8_t)(j * 7 + i);
      if (i == 3)
         CHECK(!rbmp_decode_buffer(bmp, data, 12, &w, &h, false),
               "accepted truncated BMP");
      CHECK(image_texture_load_buffer_request(&ref, IMAGE_TYPE_BMP, data,
               sizeof(data), &req, NULL, NULL), "BMP reference");
      p = rbmp_decode_buffer(bmp, data, sizeof(data), &w, &h, req.rgba);
      CHECK(p && ref.pixels && w == ref.width && h == ref.height
            && !memcmp(p, ref.pixels, w * h * sizeof(*p)), "BMP reuse pixels");
      if (!i)
         first = p;
      else
         CHECK(p == first, "lost BMP capacity");
      image_texture_free(&ref);
   }
   rbmp_free(bmp);
}

int main(void)
{
   size_t len = 0, apng_len = 0;
   uint8_t *png  = make_png(&len, false);
   uint8_t *apng = make_png(&apng_len, true);
   struct texture_image ref, img;
   image_texture_request_t req;
   image_loader_t *l;

   check_bmp_reuse();
   check_webp_prefix(webp_lossless_p3, sizeof(webp_lossless_p3), 1);
   check_vp8_window();
   check_vp8l_window();
   check_webp_window(webp_lossy_p3, sizeof(webp_lossy_p3));
   check_webp_window(webp_lossless_p3, sizeof(webp_lossless_p3));
   check_gif_window();
   check_raster_window(true, false);
   check_raster_window(false, false);
   check_raster_window(false, true);
   check_png_window(false);
   check_png_window(true);
   check_jpeg_previews(false);
   check_jpeg_previews(true);
   check_jpeg_words();
   check_jpeg_window(TEST_PROGRESSIVE, false);
   check_jpeg_window(TEST_PROGRESSIVE, true);
   check_jpeg_window(TEST_BASELINE, true);
   check_jpeg_window(TEST_GREY, false);
   check_compressed_source();
   check_capped(png, len);

   memset(&ref, 0, sizeof(ref));
   memset(&req, 0, sizeof(req));
   CHECK(image_texture_load_buffer(&ref, IMAGE_TYPE_PNG, png, len)
         && pixels_match(&ref, false), "reference decode through image_texture_load_buffer");

   /* 1: whole buffer, one untimed step */
   memset(&img, 0, sizeof(img));
   l = image_loader_new(IMAGE_TYPE_PNG, &req);
   CHECK(l && image_loader_start(l, png, len, len), "loader started on a whole buffer");
   CHECK(image_loader_step(l, NULL, 0) == IMAGE_LOADER_DONE, "untimed step runs to DONE");
   CHECK(image_loader_finish(l, &img) && pixels_match(&img, false)
         && !img.pix10 && !img.fp16 && !img.supports_rgba,
         "finished image equals the reference, format fields clear");
   image_loader_free(l);
   image_texture_free(&img);

   /* The task owns this storage across loader cleanup and reuse. */
   {
      size_t bytes = image_loader_size();
      void *storage = malloc(bytes);
      unsigned pass;
      CHECK(storage && !image_loader_init_inplace(storage, bytes - 1,
               IMAGE_TYPE_PNG, &req), "undersized loader storage rejected");
      for (pass = 0; storage && pass < 2; pass++)
      {
         memset(storage, 0xa5, bytes);
         memset(&img, 0, sizeof(img));
         l = image_loader_init_inplace(storage, bytes, IMAGE_TYPE_PNG, &req);
         CHECK(l && image_loader_start(l, png, len, len)
               && image_loader_step(l, NULL, 0) == IMAGE_LOADER_DONE
               && image_loader_finish(l, &img) && pixels_match(&img, false),
               "caller-owned loader storage produces reference pixels");
         image_loader_free(l);
         image_texture_free(&img);
      }
      free(storage);
   }

   /* 2: timed steps */
   {
      int steps = 0, transfer_steps = 0, first_pixels_step = -1;
      enum image_loader_state st = IMAGE_LOADER_RUNNING;
      memset(&img, 0, sizeof(img));
      l = image_loader_new(IMAGE_TYPE_PNG, &req);
      image_loader_start(l, png, len, len);
      /* a deadline already behind the clock: one iteration a step, so
       * the transfer takes at least as many steps as there are IDATs */
      while (st == IMAGE_LOADER_RUNNING && steps < 10000)
      {
         st = image_loader_step(l, fake_now, fake_now_v);
         steps++;
      }
      CHECK(st == IMAGE_LOADER_DONE, "timed steps reach DONE");
      CHECK(steps > (int)(len / IDAT_SPLIT), "a spent deadline still runs one iteration a step");
      CHECK(image_loader_finish(l, &img) && pixels_match(&img, false),
            "timed decode equals the reference");
      image_loader_free(l);
      image_texture_free(&img);

      /* a generous deadline: the transfer completes in one step and
       * that step stops there; the pixels come from the next */
      memset(&img, 0, sizeof(img));
      l = image_loader_new(IMAGE_TYPE_PNG, &req);
      image_loader_start(l, png, len, len);
      steps = 0;
      st    = IMAGE_LOADER_RUNNING;
      while (st == IMAGE_LOADER_RUNNING && steps < 100)
      {
         st = image_loader_step(l, fake_now, fake_now_v + 100000000);
         steps++;
         if (st == IMAGE_LOADER_RUNNING)
            transfer_steps++;
         else if (first_pixels_step < 0)
            first_pixels_step = steps;
      }
      CHECK(st == IMAGE_LOADER_DONE && transfer_steps == 1 && first_pixels_step == 2,
            "the step that completes the transfer ends there; the next brings the pixels");
      CHECK(image_loader_finish(l, &img) && pixels_match(&img, false),
            "two-step decode equals the reference");
      image_loader_free(l);
      image_texture_free(&img);
   }

   /* Split chunk headers, compressed data and CRCs at every byte. */
   {
      size_t avail = 33;
      enum image_loader_state st;
      memset(&img, 0, sizeof(img));
      l = image_loader_new(IMAGE_TYPE_PNG, &req);
      CHECK(image_loader_start(l, png, len, avail), "start bytewise PNG");
      while ((st = image_loader_step(l, NULL, 0)) == IMAGE_LOADER_WAIT && avail < len)
         image_loader_set_avail(l, ++avail);
      CHECK(st == IMAGE_LOADER_DONE && avail == len && image_loader_finish(l, &img)
            && pixels_match(&img, false), "one-byte PNG refills match full output");
      image_texture_free(&img);
      image_loader_free(l);
      l = image_loader_new(IMAGE_TYPE_PNG, &req);
      CHECK(image_loader_start(l, png, len - 12, 33), "start PNG without IEND");
      image_loader_set_avail(l, len - 12);
      CHECK(image_loader_step(l, NULL, 0) == IMAGE_LOADER_ERROR,
            "complete pixels alone do not accept a missing IEND");
      image_loader_free(l);
   }

   /* 3: a prefix that grows */
   {
      size_t avail = 8 + 25 + 40;   /* signature, IHDR, into the first IDAT */
      enum image_loader_state st;
      memset(&img, 0, sizeof(img));
      CHECK(image_loader_ready(IMAGE_TYPE_PNG, png, avail), "a PNG may start once its header is resident");
      CHECK(!image_loader_ready(IMAGE_TYPE_PNG, png, 8), "and not before");
      l = image_loader_new(IMAGE_TYPE_PNG, &req);
      CHECK(image_loader_start(l, png, len, avail), "loader started on a prefix");
      st = image_loader_step(l, NULL, 0);
      CHECK(st == IMAGE_LOADER_WAIT, "an untimed step waits at the frontier");
      CHECK(image_loader_png_probe(l) == -1, "no APNG verdict over a partial read");
      image_loader_set_avail(l, len / 2);
      st = image_loader_step(l, NULL, 0);
      CHECK(st == IMAGE_LOADER_WAIT, "waits again at the next frontier");
      image_loader_set_avail(l, (size_t)-1);
      st = image_loader_step(l, NULL, 0);
      CHECK(st == IMAGE_LOADER_DONE, "finishes once the rest has arrived");
      CHECK(image_loader_png_probe(l) == 0, "a complete still PNG is no animation");
      CHECK(image_loader_finish(l, &img) && pixels_match(&img, false),
            "prefix decode equals the reference");
      image_loader_free(l);
      image_texture_free(&img);
   }

   /* 4: abort */
   l = image_loader_new(IMAGE_TYPE_PNG, &req);
   image_loader_start(l, png, len, len);
   image_loader_set_abort(l, abort_now, NULL);
   CHECK(image_loader_step(l, NULL, 0) == IMAGE_LOADER_ERROR && aborts == 1,
         "an abort hook fails the decode at its first ask");
   CHECK(!image_loader_finish(l, &img), "nothing to finish after an abort");
   image_loader_free(l);

   /* 5: APNG */
   l = image_loader_new(IMAGE_TYPE_PNG, &req);
   image_loader_start(l, apng, apng_len, apng_len);
   CHECK(image_loader_png_probe(l) == 1, "an acTL makes the verdict animated");
   image_loader_free(l);

   /* 6: channel order */
   memset(&img, 0, sizeof(img));
   req.rgba = true;
   l = image_loader_new(IMAGE_TYPE_PNG, &req);
   image_loader_start(l, png, len, len);
   image_loader_step(l, NULL, 0);
   CHECK(image_loader_finish(l, &img) && img.supports_rgba && pixels_match(&img, true),
         "rgba requested: answered and honoured");
   image_loader_free(l);
   image_texture_free(&img);
   req.rgba = false;

   /* 7: scaling */
   {
      struct texture_image s;
      unsigned i;
      memset(&s, 0, sizeof(s));
      s.width  = 8;
      s.height = 8;
      s.pixels = (uint32_t*)malloc(64 * sizeof(uint32_t));
      for (i = 0; i < 64; i++)
         s.pixels[i] = 0xff336699u;
      CHECK(image_texture_scale(&s, 0, 4) && s.width == 4 && s.height == 4
            && s.pixels[0] == 0xff336699u && s.pixels[15] == 0xff336699u,
            "the cap reduces 8x8 to 4x4 and a flat image stays flat");
      CHECK(image_texture_scale(&s, 8, 0) && s.width == 8 && s.height == 8
            && s.pixels[63] == 0xff336699u,
            "an edge under the threshold is upscaled by a whole factor");
      CHECK(!image_texture_scale(&s, 0, 16), "within the cap: untouched");
      s.fp16 = true;
      CHECK(!image_texture_scale(&s, 64, 4), "half floats are left at their size");
      free(s.pixels);
   }

   /* Same dimensions, different inflate padding. The first RGBA
    * decode may need a larger buffer. The second must reuse it. */
   {
      struct rpng_pool pool = {0};
      image_texture_request_t request = {0};
      size_t rgba_len;
      uint8_t *rgba = make_png_size(&rgba_len, false, W, H, IDAT_SPLIT, 4);
      uint32_t *previous = NULL;
      unsigned pass;
      request.rgba = true;
      for (pass = 0; pass < 3; pass++)
      {
         struct texture_image frame = {0};
         CHECK(image_texture_load_buffer_sink_pooled(&pool, NULL, NULL,
                  &frame, IMAGE_TYPE_PNG, pass ? rgba : png,
                  pass ? rgba_len : len, &request, NULL, NULL, NULL, 0, NULL)
               && pixels_match(&frame, true), "pooled PNG output");
         if (pass == 2)
            CHECK(previous && previous == frame.pixels, "reuse padded PNG output");
         previous = frame.pixels;
         rpng_pool_recycle_output(&pool, frame.pixels);
      }
      rpng_pool_release(&pool);
      free(rgba);
   }

   /* 5b: a file load answers the APNG question from its own read */
   {
      static const char *still_name = "image_loader_probe_still.png";
      static const char *anim_name  = "image_loader_probe_anim.png";
      FILE *f;
      int probe_still = -2, probe_anim = -2;
      if ((f = fopen(still_name, "wb")))
      {
         fwrite(png, 1, len, f);
         fclose(f);
      }
      if ((f = fopen(anim_name, "wb")))
      {
         fwrite(apng, 1, apng_len, f);
         fclose(f);
      }
      memset(&img, 0, sizeof(img));
      CHECK(image_texture_load_request_ex(&img, still_name, &req, NULL,
               NULL, &probe_still) && pixels_match(&img, false)
            && probe_still == 0, "a still file decodes and says so");
      image_texture_free(&img);
      memset(&img, 0, sizeof(img));
      CHECK(image_texture_load_request_ex(&img, anim_name, &req, NULL,
               NULL, &probe_anim) && probe_anim == 1,
            "an APNG file decodes its first frame and says it is animated");
      image_texture_free(&img);
      probe_still = probe_anim = -2;
      CHECK(image_texture_load_request_sink_probe(&img, still_name, &req,
               NULL, NULL, &probe_still, 2, &image_texture_downscale_sink)
            && probe_still == 0, "row sink identifies a still PNG");
      image_texture_free(&img);
      CHECK(image_texture_load_request_sink_probe(&img, anim_name, &req,
               NULL, NULL, &probe_anim, 2, &image_texture_downscale_sink)
            && probe_anim == 1, "row sink identifies an animated PNG");
      image_texture_free(&img);
      {
         struct image_png_batch batch = {0};
         struct texture_image first = {0};
         CHECK(image_texture_load_request_sink_batch(&batch, &first, anim_name,
                  &req, NULL, NULL, &probe_anim, 2, &image_texture_downscale_sink)
               && probe_anim == 1, "batch decodes animated PNG");
         CHECK(image_texture_load_request_sink_batch(&batch, &img, still_name,
                  &req, NULL, NULL, &probe_still, 4096, &image_texture_downscale_sink)
               && probe_still == 0, "batch resets animation verdict");
         image_png_batch_release(&batch);
         CHECK(first.pixels && pixels_match(&img, false),
               "returned images survive batch reuse and release");
         image_texture_free(&first);
         image_texture_free(&img);
      }
      remove(still_name);
      remove(anim_name);
   }

   /* 8: a set */
   {
      static const char *names[5] = {
         "image_loader_set_0.png", "image_loader_set_1.png",
         "image_loader_none.png", "", "image_loader_set_2.png" };
      const char *paths[6];
      struct texture_image imgs[6];
      unsigned i, ok = 1, batch;
      for (i = 0; i < 5; i++)
      {
         FILE *f;
         paths[i] = names[i];
         if (i == 2 || i == 3)
            continue;
         if ((f = fopen(names[i], "wb")))
         {
            fwrite(png, 1, len, f);
            fclose(f);
         }
      }
      paths[5] = NULL;
      {
         void *spare = NULL;
         int first = -1;
         RFILE *held;
         filestream_open_read_cached(names[0], read_signature, &first, &spare);
         CHECK(first == 137, "consume the first PNG signature");
         held = filestream_open_read_cached(names[1], keep_after_signature,
               &first, &spare);
         filestream_open_read_cached(names[2], read_signature, &first, &spare);
         first = -1;
         filestream_open_read_cached(names[4], read_signature, &first, &spare);
         free(spare);
         CHECK(first == 137 && held && filestream_getc(held) == 'P',
               "escaped stream keeps its cursor across failed opens and reuse");
         if (held)
            filestream_close(held);
      }
      req.rgba = false;
      /* Exercise successive joins with the same output storage. */
      for (batch = 0; batch < 16; batch++)
      {
         if (batch & 2)
         {
            prefix_test_t test = {imgs, 0, false};
            image_texture_load_set_split(paths, imgs, 6, &req,
                  batch / 2 + 1, check_prefix, &test);
            if (test.calls != 1 || !test.ready)
               ok = 0;
         }
         else if (batch & 1)
         {
            uintptr_t state[2] = {0, 0};
            if (image_texture_load_set_with_work(paths, imgs, 6, &req,
                     caller_work, state) != 3 || state[0] != 1)
               ok = 0;
#ifdef HAVE_THREADS
            if (state[1] != sthread_get_current_thread_id())
               ok = 0;
#endif
         }
         else if (image_texture_load_set(paths, imgs, 6, &req) != 3)
            ok = 0;
         for (i = 0; i < 6; i++)
         {
            bool want = (i == 0 || i == 1 || i == 4);
            if (want ? !pixels_match(&imgs[i], false) : (imgs[i].pixels != NULL))
               ok = 0;
            image_texture_free(&imgs[i]);
         }
      }
      CHECK(ok, "successive sets decode their files; missing, empty and NULL paths stay empty");
      {
         const char *many[33];
         struct texture_image *out = (struct texture_image*)calloc(33, sizeof(*out));
         for (i = 0; i < 33; i++)
            many[i] = names[i % 2];
         ok = out && image_texture_load_set(many, out, 33, &req) == 33;
         for (i = 0; out && i < 33; i++)
         {
            if (!pixels_match(&out[i], false))
               ok = 0;
            image_texture_free(&out[i]);
         }
         free(out);
         CHECK(ok, "sets larger than the worker count retain every decoded image");
      }
      for (i = 0; i < 5; i++)
         if (i != 2 && i != 3)
            remove(names[i]);
   }
   {
      static unsigned hits[64];
      unsigned i, ok = 1;
      memset(hits, 0, sizeof(hits));
      image_texture_set_run(64, set_hit, hits);
      for (i = 0; i < 64; i++)
         if (hits[i] != 1)
            ok = 0;
      CHECK(ok, "image_texture_set_run calls every index exactly once");
      memset(hits, 0, sizeof(hits));
      ok = 1;
      for (i = 0; i < 16; i++)
         image_texture_set_run_pooled(4, set_hit, hits);
      for (i = 0; i < 64; i++)
         if (hits[i] != (i < 4 ? 16 : 0))
            ok = 0;
      CHECK(ok, "small pooled batches join before reusing the canvas");
   }

   test_orientation();
   test_animation_orientation();
   image_texture_free(&ref);
   free(png);
   free(apng);
   printf("%s\n", fails ? "FAILED" : "PASS");
   return fails ? 1 : 0;
}
