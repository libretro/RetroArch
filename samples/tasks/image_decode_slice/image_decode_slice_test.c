/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image_decode_slice_test.c).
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

/* Regression test for the shared decode window in tasks/task_image.c.
 *
 * The transfer and process loops there used to spin against
 * frame_duration per task, and retro_task_regular_gather() runs
 * every running task's handler once per frame, so the per-task
 * budget multiplied: eight concurrent large decodes could each
 * legitimately consume a full frame of CPU in a single gather.  The
 * fix is a window shared across image tasks - and its period must
 * exceed its allowance, because with the two equal, a task that
 * consumes its whole allowance has by definition aged the window a
 * full period, so the next task in the same gather finds it expired,
 * resets it, and takes a full allowance too: the multiplication
 * survives the "fix" intact.  That variant passed inspection and
 * failed simulation, which is why this test exists in this exact
 * shape.
 *
 * The unit under test is the shipping tasks/task_image.c (and
 * tasks/task_file_transfer.c under it), compiled from the tree, with
 * the frontend stubbed at link time.  Time is the test's instrument:
 * cpu_features_get_time_usec() is provided here, not linked from
 * features_cpu.c, and every observation of the clock advances it by
 * a fixed quantum.  Loop iterations therefore consume deterministic
 * "time", the decode loops become budget-bound exactly as they are
 * against a wall clock, and the cost of a gather is readable as the
 * fake-clock delta across task_queue_check() - no real-time
 * measurement, no flakiness, and the same arithmetic the shipping
 * slice performs.
 *
 * The workload is a synthesized PNG whose zlib stream is split
 * across thousands of tiny IDAT chunks: rpng_iterate_image() walks
 * one chunk per call, so the TRANSFER loop has far more iterations
 * available than any single allowance covers and every decode gather
 * is time-bound, not work-bound.  The stream itself is stored
 * (uncompressed) deflate, built by hand, so the fixture needs no
 * compressor and the decoded pixels are exactly predictable.
 *
 * Checks:
 *   - eight concurrent decodes: no gather's decode cost may exceed
 *     a small multiple of one frame_duration.  The pre-fix code and
 *     the period==allowance variant both cost ~8 frame_durations per
 *     gather here and fail loudly.
 *   - a single decode still gets the full frame_duration per gather
 *     it always had: at least one mid-decode gather must consume it.
 *   - every load still decodes correctly to the end: dimensions and
 *     a pixel spot-check on the delivered image, so the budget
 *     rework cannot have broken the decode itself.
 *
 * Build:  make            (SANITIZER=address,undefined for a checked run)
 * Run:    ./image_decode_slice_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <encodings/crc32.h>
#include <features/features_cpu.h>
#include <formats/image.h>
#include <queues/task_queue.h>

#include "../../../configuration.h"
#include "../../../gfx/video_driver.h"
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_surface.h"
#include "../../../tasks/tasks_internal.h"
#include "../../../tasks/task_file_transfer.h"
#include "../../../tasks/task_image_art.h"

/* ---- deterministic clock ----------------------------------------- */

/* Every observation advances time: loop iterations cost exactly one
 * quantum each, so a budget of FRAME_USEC admits about
 * FRAME_USEC / CLOCK_QUANTUM_USEC of them. */
#define CLOCK_QUANTUM_USEC 250
#define FRAME_USEC         16666   /* frame_duration at the stubbed 60 Hz */

static retro_time_t fake_now = 1000000;

retro_time_t cpu_features_get_time_usec(void)
{
   fake_now += CLOCK_QUANTUM_USEC;
   return fake_now;
}

/* SIMD-dispatch query from the crc32/deflate helpers; scalar paths
 * are fine for a correctness test and keep the fake clock the only
 * features_cpu symbol with behavior. */
uint64_t cpu_features_get(void)
{
   return 0;
}

/* ---- frontend stubs ---------------------------------------------- */

static settings_t stub_settings;

settings_t *config_get_ptr(void)
{
   stub_settings.floats.video_refresh_rate = 60.0f;
   return &stub_settings;
}

bool video_driver_test_all_flags(enum display_flags testflag)
{
   (void)testflag;
   return false;                 /* no 10-bit path */
}

/* The image task asks the surface layer what the driver wants before
 * it decodes; here there is no driver, so the answer is what a
 * software path takes: ARGB words, 8 bits a channel, no in-place
 * texture update. */
bool gfx_surface_query_requirements(unsigned width,
      gfx_surface_requirements_t *req)
{
   if (!req)
      return false;
   req->rgba       = false;
   req->formats    = IMAGE_PIXFMT_8888;
   req->preferred  = IMAGE_PIXFMT_8888;
   req->can_update = false;
   req->pitch      = (size_t)width * sizeof(uint32_t);
   req->align      = 4;
   return true;
}

/* The request the frontend makes from those answers: 8-bit only */
void gfx_surface_image_request(image_texture_request_t *req,
      bool rgba, unsigned flags)
{
   req->rgba            = rgba;
   req->want_10bit      = false;
   req->want_fp16       = false;
   req->want_compressed = (flags & GFX_SURFACE_REQ_COMPRESSED) ? true : false;
}

uint32_t video_driver_get_disp_flags(void)
{
   return 0;                     /* no RGBA reorder */
}

bool video_driver_texture_load(void *data,
      enum texture_filter_type filter_type, uintptr_t *id)
{
   (void)data;
   (void)filter_type;
   if (id)
      *id = 1;
   return true;
}

bool video_driver_texture_unload(uintptr_t *id)
{
   if (id)
      *id = 0;
   return true;
}

enum texture_filter_type gfx_display_texture_filter(void)
{
   return TEXTURE_FILTER_LINEAR;
}

/* ---- PNG fixture -------------------------------------------------- */

/* Grayscale 8-bit, every scanline filter 0 and every pixel the row
 * index mod 256, so the decoded ARGB is exactly predictable. */
#define FIX_W          256
#define FIX_H          2400
#define FIX_IDAT_SPLIT 240     /* bytes of zlib stream per IDAT chunk */

static void put_be32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24);
   p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >>  8);
   p[3] = (uint8_t)(v      );
}

static void png_chunk(FILE *f, const char *type,
      const uint8_t *data, size_t len)
{
   uint8_t hdr[8];
   uint8_t crc[4];
   uint32_t c;
   put_be32(hdr, (uint32_t)len);
   memcpy(hdr + 4, type, 4);
   c = encoding_crc32(0, hdr + 4, 4);
   if (len)
      c = encoding_crc32(c, data, len);
   put_be32(crc, c);
   fwrite(hdr, 1, 8, f);
   if (len)
      fwrite(data, 1, len, f);
   fwrite(crc, 1, 4, f);
}

static int write_fixture_png(const char *path)
{
   static const uint8_t sig[8] =
         { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
   size_t   raw_len  = (size_t)FIX_H * (FIX_W + 1);
   uint8_t *raw      = (uint8_t*)malloc(raw_len);
   size_t   zcap     = raw_len + (raw_len / 65535 + 2) * 5 + 8;
   uint8_t *z        = (uint8_t*)malloc(zcap);
   size_t   zlen     = 0;
   uint32_t s1       = 1, s2 = 0;
   size_t   off, y;
   FILE    *f;

   if (!raw || !z)
   {
      free(raw);
      free(z);
      return 0;
   }

   for (y = 0; y < (size_t)FIX_H; y++)
   {
      uint8_t *row = raw + y * (FIX_W + 1);
      row[0] = 0;                          /* filter: none */
      memset(row + 1, (int)(y & 0xff), FIX_W);
   }

   /* zlib header, then stored deflate blocks, then adler32 */
   z[zlen++] = 0x78;
   z[zlen++] = 0x01;
   for (off = 0; off < raw_len; )
   {
      size_t blk = raw_len - off;
      if (blk > 65535)
         blk = 65535;
      z[zlen++] = (off + blk >= raw_len) ? 0x01 : 0x00; /* BFINAL */
      z[zlen++] = (uint8_t)(blk & 0xff);                /* LEN    */
      z[zlen++] = (uint8_t)(blk >> 8);
      z[zlen++] = (uint8_t)(~blk & 0xff);               /* NLEN   */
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

   if (!(f = fopen(path, "wb")))
   {
      free(raw);
      free(z);
      return 0;
   }
   fwrite(sig, 1, 8, f);
   {
      uint8_t ihdr[13];
      put_be32(ihdr,     FIX_W);
      put_be32(ihdr + 4, FIX_H);
      ihdr[8]  = 8;   /* bit depth   */
      ihdr[9]  = 0;   /* grayscale   */
      ihdr[10] = 0;   /* compression */
      ihdr[11] = 0;   /* filter      */
      ihdr[12] = 0;   /* interlace   */
      png_chunk(f, "IHDR", ihdr, 13);
   }
   /* the zlib stream split across many small IDATs is the point:
    * one rpng_iterate_image() call consumes one chunk, so the
    * TRANSFER loop has thousands of iterations to be budgeted */
   for (off = 0; off < zlen; off += FIX_IDAT_SPLIT)
   {
      size_t c = zlen - off;
      if (c > FIX_IDAT_SPLIT)
         c = FIX_IDAT_SPLIT;
      png_chunk(f, "IDAT", z + off, c);
   }
   png_chunk(f, "IEND", NULL, 0);
   fclose(f);
   free(raw);
   free(z);
   return 1;
}

/* ---- driver ------------------------------------------------------- */

static int test_fails;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL: %s\n", msg); \
         test_fails++; \
      } \
      else \
         printf("ok:   %s\n", msg); \
   } while (0)

static int cb_done;
static int cb_bad_image;
static size_t art_read, art_total;

/* An 8-bit PNG says so in every format field: a driver reads a stray
 * fp16 or pix10 as half floats or packed 10-bit and sizes the texture
 * from it. The task's image is malloc'd, so under ASan a field it left
 * unset holds the 0xbe fill - read here as the byte it is, since a bool
 * holding anything but 0 or 1 may well test false. */
static int image_format_fields_clear(const struct texture_image *img)
{
   unsigned char f, p;
   memcpy(&f, &img->fp16,  1);
   memcpy(&p, &img->pix10, 1);
   return f == 0 && p == 0;
}

static void image_loaded_cb(retro_task_t *task,
      void *task_data, void *user_data, const char *error)
{
   struct texture_image *img = (struct texture_image*)task_data;
   (void)task;
   if (user_data)
      nbio_xfer_progress((nbio_handle_t*)task->state, &art_read, &art_total);
   if (error || !img || img->width != FIX_W || img->height != FIX_H
         || !img->pixels || !image_format_fields_clear(img))
      cb_bad_image++;
   else
   {
      /* row 100 decodes to gray 100: ARGB 0xff646464 */
      uint32_t px = img->pixels[(size_t)100 * FIX_W];
      if (px != 0xff646464u)
         cb_bad_image++;
   }
   if (img && user_data != (void*)2)
   {
      image_texture_free(img);
      free(img);
   }
   cb_done++;
}

/* ---- a set of stills ---- */
static int set_order[8];
static int set_seen, set_good, set_null, set_probe_still;

static void set_borrow_cb(struct texture_image *img, int probe, void *ud)
{
   (void)ud;
   set_seen++;
   if (!img)
      set_null++;
   else if (img->pixels && img->width == FIX_W && img->height == FIX_H && probe == 0)
      set_good++;
}

static void set_item_cb(struct texture_image *img, int png_probe,
      void *item_ud)
{
   int idx = (int)(intptr_t)item_ud;
   if (set_seen < 8)
      set_order[set_seen] = idx;
   set_seen++;
   if (!img)
      set_null++;
   else
   {
      if (     img->width == FIX_W && img->height == FIX_H && img->pixels
            && image_format_fields_clear(img)
            && img->pixels[(size_t)100 * FIX_W] == 0xff646464u)
         set_good++;
      if (png_probe == 0)
         set_probe_still++;
      image_texture_free(img);
      free(img);
   }
}

static bool set_cancel_finder(retro_task_t *task, void *ud)
{
   uint64_t tag;
   (void)ud;
   if (task_image_set_tag(task, &tag) && tag == 77)
      task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
   return false;
}

static void set_pump(void)
{
   int guard = 100000;
   while (guard-- > 0)
   {
      task_queue_check();
      if (set_seen >= 4)
         break;
   }
}

/* Pump the queue to completion, recording the most expensive gather
 * in fake microseconds.  'skip' gathers at the front are excluded
 * from the max (the first mixes file I/O with decode); the last
 * gather before completion is excluded too, since it is legitimately
 * short. */
static retro_time_t pump_and_measure(int expect, int skip,
      retro_time_t *out_last_full)
{
   retro_time_t worst = 0;
   retro_time_t prev  = 0;
   int gather         = 0;
   int guard          = 200000;

   while (cb_done < expect && guard-- > 0)
   {
      retro_time_t t0 = fake_now;
      retro_time_t cost;
      task_queue_check();
      cost = fake_now - t0;
      gather++;
      if (gather > skip && cb_done < expect)
      {
         if (cost > worst)
            worst = cost;
         prev = cost;
      }
   }
   if (out_last_full)
      *out_last_full = prev;
   if (guard <= 0)
      printf("FAIL: pump guard exhausted (%d/%d done)\n",
            cb_done, expect);
   return worst;
}

static bool write_flac_art(void)
{
   uint8_t header[42], picture[36], copy[512];
   FILE *png = fopen("slice_fixture.png", "rb");
   FILE *flac;
   long size;
   size_t n;
   if (!png) return false;
   fseek(png, 0, SEEK_END); size = ftell(png); rewind(png);
   flac = fopen("slice_art.flac", "wb");
   if (!flac) { fclose(png); return false; }
   memset(header, 0, sizeof(header));
   memcpy(header, "fLaC", 4); header[7] = 34;
   fwrite(header, 1, sizeof(header), flac);
   memset(picture, 0, sizeof(picture));
   picture[0] = 0x86;
   picture[1] = (uint8_t)((size + 32) >> 16);
   picture[2] = (uint8_t)((size + 32) >> 8);
   picture[3] = (uint8_t)(size + 32);
   put_be32(picture + 4, 3);
   put_be32(picture + 32, (uint32_t)size);
   fwrite(picture, 1, sizeof(picture), flac);
   while ((n = fread(copy, 1, sizeof(copy), png)) != 0)
      fwrite(copy, 1, n, flac);
   fclose(png);
   /* The decoder must finish from metadata, without touching this tail. */
   fseek(flac, 8 * 1024 * 1024, SEEK_CUR); fputc(0, flac);
   fclose(flac);
   flac = fopen("slice_no_art.flac", "wb");
   if (!flac) return false;
   header[4] = 0x80;
   fwrite(header, 1, sizeof(header), flac); fclose(flac);
   return true;
}

static void xex_art_parser(void)
{
   uint8_t data[200] = {0};
   uint8_t *db = data + 128;
   task_image_art_t art;
   size_t avail;
   bool frontier = true;
   memcpy(data, "XEX2", 4);
   put_be32(data + 8, 96); put_be32(data + 20, 3);
   put_be32(data + 24, 0x10201); put_be32(data + 28, 0x82000000);
   put_be32(data + 32, 0x2ff); put_be32(data + 36, 48);
   put_be32(data + 40, 0x3ff); put_be32(data + 44, 68);
   put_be32(data + 48, 20); memcpy(data + 52, "4D530001", 8);
   put_be32(data + 60, 0x82000020); put_be32(data + 64, 72);
   put_be32(data + 68, 8);
   memcpy(db, "XDBF", 4);
   put_be32(db + 8, 2); put_be32(db + 12, 1);
   db[25] = 2; db[32] = 0x80;
   put_be32(db + 34, 4); put_be32(db + 38, 8);
   memcpy(db + 64, "\x89PNG\r\n\x1a\n", 8);
   memset(&art, 0, sizeof(art));
   for (avail = 0; avail < sizeof(data); avail++)
      if (task_image_art_scan(&art, data, sizeof(data), avail) != 0)
         frontier = false;
   CHECK(frontier && task_image_art_scan(&art, data, sizeof(data), avail) == 1
         && art.payload == db + 64 && art.size == 8 && art.type == IMAGE_TYPE_PNG
         && task_image_art_path("Default.XeX"), "XEX title icon respects available bytes");
   {
      FILE *png = fopen("slice_fixture.png", "rb");
      FILE *xex = fopen("slice_icon.xex", "wb");
      if (png && xex)
      {
         uint8_t bytes[512];
         size_t n;
         fseek(png, 0, SEEK_END); n = (size_t)ftell(png); rewind(png);
         put_be32(data + 64, (uint32_t)n + 64);
         put_be32(db + 38, (uint32_t)n);
         fwrite(data, 1, 192, xex);
         while ((n = fread(bytes, 1, sizeof(bytes), png)) != 0)
            fwrite(bytes, 1, n, xex);
         fseek(xex, 8 * 1024 * 1024, SEEK_CUR); fputc(0, xex);
         put_be32(data + 64, 72); put_be32(db + 38, 8);
      }
      if (png) fclose(png);
      if (xex) fclose(xex);
   }
   put_be32(data + 68, 24); put_be32(data + 72, 1);
   put_be32(data + 76, 32); put_be32(data + 80, 16);
   put_be32(data + 84, 72); put_be32(data + 60, 0x82000030);
   memset(&art, 0, sizeof(art));
   CHECK(task_image_art_scan(&art, data, avail, avail) == 1
         && art.payload == db + 64, "XEX basic zero fill maps the title resource");
   db[32] = 0;
   memset(&art, 0, sizeof(art));
   CHECK(task_image_art_scan(&art, data, avail, avail) < 0, "XEX skips other images");
   db[32] = 0x80;
   put_be32(db + 34, 0xffffffffu);
   memset(&art, 0, sizeof(art));
   CHECK(task_image_art_scan(&art, data, avail, avail) < 0, "XEX rejects invalid image offset");
   put_be32(db + 34, 4); data[73] = 1;
   memset(&art, 0, sizeof(art));
   CHECK(task_image_art_scan(&art, data, avail, avail) < 0, "XEX skips encrypted payload");
}

static void flac_art_parser(void)
{
   uint8_t data[128];
   task_image_art_t art;
   size_t avail;
   int result;
   bool frontier = true;
   memset(data, 0, sizeof(data));
   memcpy(data, "fLaC", 4); data[7] = 34;
   data[42] = 6; data[45] = 40;
   put_be32(data + 46, 4); put_be32(data + 74, 8);
   memcpy(data + 78, "\x89PNG\r\n\x1a\n", 8);
   data[86] = 0x86; data[89] = 35;
   put_be32(data + 90, 3); put_be32(data + 118, 3);
   data[122] = 255; data[123] = 216; data[124] = 255;
   memset(&art, 0, sizeof(art));
   for (avail = 0; avail <= 125; avail++)
   {
      do { result = task_image_art_scan(&art, data, 125, avail); }
      while (result == 2);
      if (avail < 125 && result != 0) frontier = false;
   }
   CHECK(frontier, "artwork waits at the available byte frontier");
   CHECK(result == 1 && art.offset == 122 && art.size == 3
         && art.type == IMAGE_TYPE_JPEG, "front cover wins over an earlier picture without copying");
   memset(&art, 0, sizeof(art));
   data[42] = 0x86;
   do { result = task_image_art_scan(&art, data, 86, 86); } while (result == 2);
   CHECK(result == 1 && art.offset == 78 && art.size == 8,
         "non-front artwork is a fallback");
   memset(&art, 0, sizeof(art)); put_be32(data + 50, 0xffffffffu);
   do { result = task_image_art_scan(&art, data, 86, 86); } while (result == 2);
   CHECK(result == -1, "malformed picture lengths are rejected");
   memset(&art, 0, sizeof(art));
   CHECK(task_image_art_scan(&art, data, 3, 3) == -1, "truncated FLAC is rejected");
   CHECK(task_image_art_path("album.FLAC") && task_image_art_path("a.Mp3")
         && task_image_art_path("a.M4a") && task_image_art_path("a.m4B")
         && task_image_art_path("a.OGg") && task_image_art_path("a.ogA")
         && task_image_art_path("a.OpUs") && !task_image_art_path("album.flac.png")
         && !task_image_art_path("a.") && !task_image_art_path("a.m4")
         && !task_image_art_path("a.opu") && !task_image_art_path("a.ogga")
         && !task_image_art_path("a.mp4") && !task_image_art_path(NULL),
         "artwork suffix detection is case independent and exact");
}


static void art_put_le32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
   p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void art_put_sync(uint8_t *p, size_t v)
{
   p[0] = (uint8_t)((v >> 21) & 127); p[1] = (uint8_t)((v >> 14) & 127);
   p[2] = (uint8_t)((v >> 7) & 127); p[3] = (uint8_t)(v & 127);
}

static bool art_write_id3(const uint8_t *png, size_t n, unsigned version, bool unsync)
{
   uint8_t tag[10], frame[10], *body;
   size_t header = version == 2 ? 6 : 10, i, out = 0, bytes = n + 6;
   char name[64];
   FILE *f;
   body = (uint8_t*)calloc(1, 2 * (n + 32));
   if (!body) return false;
   if (version == 2)
   {
      memcpy(frame, "PIC", 3); frame[3] = (uint8_t)(bytes >> 16);
      frame[4] = (uint8_t)(bytes >> 8); frame[5] = (uint8_t)bytes;
   }
   else
   {
      bytes = n + 13;
      memset(frame, 0, sizeof(frame)); memcpy(frame, "APIC", 4);
      if (version == 4) art_put_sync(frame + 4, bytes);
      else put_be32(frame + 4, (uint32_t)bytes);
      if (unsync && version == 4) frame[9] = 2;
   }
   memcpy(body, frame, header);
   if (version == 2) { memcpy(body + header + 1, "PNG", 3); body[header + 4] = 3; bytes = 6; }
   else { memcpy(body + header + 1, "image/png", 9); body[header + 11] = 3; bytes = 13; }
   memcpy(body + header + bytes, png, n);
   bytes += header + n;
   memset(tag, 0, sizeof(tag)); memcpy(tag, "ID3", 3); tag[3] = (uint8_t)version;
   if (unsync)
   {
      uint8_t *encoded = (uint8_t*)malloc(2 * bytes);
      if (!encoded) { free(body); return false; }
      for (i = version == 4 ? header : 0; i < bytes; i++)
      {
         encoded[out++] = body[i];
         if (body[i] == 255) encoded[out++] = 0;
      }
      if (version == 4)
      {
         art_put_sync(body + 4, out);
         memmove(body + header, encoded, out); out += header;
      }
      else { memcpy(body, encoded, out); tag[5] = 128; }
      free(encoded); bytes = out;
   }
   art_put_sync(tag + 6, bytes);
   snprintf(name, sizeof(name), "slice_id3_%u_%u.mp3", version, unsync ? 1 : 0);
   f = fopen(name, "wb");
   if (!f) { free(body); return false; }
   fwrite(tag, 1, 10, f); fwrite(body, 1, bytes, f);
   fseek(f, 8 * 1024 * 1024, SEEK_CUR); fputc(0, f); fclose(f); free(body);
   return true;
}

static void art_atom(FILE *f, const char *name, size_t n)
{
   uint8_t header[8];
   put_be32(header, (uint32_t)n); memcpy(header + 4, name, 4);
   fwrite(header, 1, 8, f);
}

static bool art_write_m4a(const uint8_t *png, size_t n, bool trailing)
{
   FILE *f = fopen(trailing ? "slice_tail.m4a" : "slice_head.m4a", "wb");
   uint8_t zero[8] = {0};
   size_t metadata = 8 * 6 + 4 + 8 + n;
   if (!f) return false;
   art_atom(f, "ftyp", 16); fwrite("M4A \0\0\0\0", 1, 8, f);
   if (trailing)
   {
      art_atom(f, "mdat", 8 * 1024 * 1024);
      fseek(f, 8 * 1024 * 1024 - 8, SEEK_CUR);
   }
   art_atom(f, "moov", metadata); art_atom(f, "udta", metadata - 8);
   art_atom(f, "meta", metadata - 16); fwrite(zero, 1, 4, f);
   art_atom(f, "ilst", metadata - 28); art_atom(f, "covr", metadata - 36);
   art_atom(f, "data", n + 16); fwrite(zero, 1, 8, f); fwrite(png, 1, n, f);
   if (!trailing) { fseek(f, 8 * 1024 * 1024, SEEK_CUR); fputc(0, f); }
   fclose(f); return true;
}

static void art_ogg_packet(FILE *f, const uint8_t *packet, size_t n, unsigned sequence)
{
   bool continued = false;
   do
   {
      uint8_t header[282];
      size_t bytes = n > 65024 ? 65025 : n, segments = bytes / 255 + (bytes < 65025 ? 1 : 0), i;
      memset(header, 0, sizeof(header)); memcpy(header, "OggS", 4);
      header[5] = (uint8_t)(sequence == 0 ? 2 : continued ? 1 : 0);
      art_put_le32(header + 14, 17); art_put_le32(header + 18, sequence++);
      header[26] = (uint8_t)segments;
      for (i = 0; i < segments; i++) header[27 + i] = (uint8_t)(i < bytes / 255 ? 255 : bytes % 255);
      fwrite(header, 1, 27 + segments, f); fwrite(packet, 1, bytes, f);
      packet += bytes; n -= bytes; continued = bytes == 65025;
   } while (n || continued);
}

static bool art_write_ogg(const uint8_t *png, size_t n, bool opus, bool legacy)
{
   static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
   const char *key = legacy ? "COVERART=" : "METADATA_BLOCK_PICTURE=";
   size_t keylen = strlen(key), raw = legacy ? n : n + 32, i, out = 0;
   uint8_t *picture = (uint8_t*)calloc(1, raw), *tag;
   size_t start = opus ? 8 : 7, b64 = 4 * ((raw + 2) / 3), total = start + 12 + keylen + b64;
   FILE *f;
   if (!picture) return false;
   tag = (uint8_t*)calloc(1, total);
   if (!tag) { free(picture); return false; }
   if (!legacy) { put_be32(picture, 3); put_be32(picture + 28, (uint32_t)n); }
   memcpy(picture + (legacy ? 0 : 32), png, n);
   memcpy(tag, opus ? "OpusTags" : "\3vorbis", start);
   art_put_le32(tag + start + 4, 1); art_put_le32(tag + start + 8, (uint32_t)(keylen + b64));
   memcpy(tag + start + 12, key, keylen); out = start + 12 + keylen;
   for (i = 0; i < raw; i += 3)
   {
      unsigned a = picture[i], b = i + 1 < raw ? picture[i + 1] : 0, c = i + 2 < raw ? picture[i + 2] : 0;
      tag[out++] = alphabet[a >> 2]; tag[out++] = alphabet[((a & 3) << 4) | (b >> 4)];
      tag[out++] = i + 1 < raw ? alphabet[((b & 15) << 2) | (c >> 6)] : '=';
      tag[out++] = i + 2 < raw ? alphabet[c & 63] : '=';
   }
   f = fopen(opus ? legacy ? "slice_legacy.opus" : "slice_art.opus" : "slice_art.ogg", "wb");
   if (!f) { free(picture); free(tag); return false; }
   art_ogg_packet(f, (const uint8_t*)(opus ? "OpusHead" : "\1vorbis"), opus ? 8 : 7, 0);
   art_ogg_packet(f, tag, total, 1);
   fseek(f, 8 * 1024 * 1024, SEEK_CUR); fputc(0, f); fclose(f);
   free(picture); free(tag); return true;
}

static void art_parser_edges(void)
{
   uint8_t data[256];
   task_image_art_t art;
   size_t avail, i;
   int result;
   bool frontier = true, bounded = true;
   memset(data, 0, sizeof(data)); memcpy(data, "ID3\4", 4);
   art_put_sync(data + 6, 48);
   memcpy(data + 10, "APIC", 4); art_put_sync(data + 14, 14); data[19] = 2;
   memcpy(data + 21, "x\0\4\0\xff\0\xd8\xff\0", 9);
   /* Add enough bytes to distinguish a JPEG, with two APIC frames. */
   memcpy(data + 34, "APIC", 4); art_put_sync(data + 38, 14); data[43] = 2;
   memcpy(data + 45, "x\0\3\0\xff\0\xd8\xff\0", 9);
   for (avail = 0; avail <= 58; avail++)
   {
      memset(&art, 0, sizeof(art));
      do { result = task_image_art_scan(&art, data, 58, avail); } while (result == 2);
      if (avail < 58 && result != 0) frontier = false;
      if (avail == 58)
         CHECK(result == 1 && art.type == IMAGE_TYPE_JPEG && art.payload == art.picture + 5,
               "unsynchronised front APIC replaces owned fallback");
      task_image_art_free(&art);
   }
   CHECK(frontier, "ID3 never reads beyond the resident prefix");
   memcpy(data + 49, "\x89PNG\r\n\x1a\n", 8);
   memset(&art, 0, sizeof(art));
   do { result = task_image_art_scan(&art, data, 58, 58); } while (result == 2);
   CHECK(result == 1 && art.payload == data + 49 && !art.picture && !art.scratch,
         "unchanged front APIC borrows the transfer and releases the owned fallback");
   task_image_art_free(&art);
   data[3] = 3; data[5] = 128; data[19] = data[43] = 0;
   memmove(data + 25, data + 49, 8);
   memset(&art, 0, sizeof(art));
   do { result = task_image_art_scan(&art, data, 58, 58); } while (result == 2);
   CHECK(result == 1 && art.payload == data + 49 && !art.buffer,
         "unchanged unsynchronised tag borrows the transfer");
   task_image_art_free(&art);
   {
      uint8_t *frame = (uint8_t*)malloc(65540);
      CHECK(frame != NULL, "allocate APIC boundary fixture");
      if (frame)
      {
         for (i = 65535; i <= 65536; i++)
         {
            memset(frame, 7, 65540);
            frame[i] = 255;
            frame[i + 1] = 0;
            memset(&art, 0, sizeof(art));
            art.decode_end = 65540;
            do { result = task_image_art_unsync(&art, frame, &art.scratch, 0); }
            while (result == 2);
            CHECK(result == 1 && art.decode_out == 65539 && art.scratch
                  && !memcmp(art.scratch, frame, i + 1)
                  && !memcmp(art.scratch + i + 1, frame + i + 2, 65538 - i),
                  "APIC escape at or after a slice boundary");
            task_image_art_free(&art);
         }
         free(frame);
      }
   }
   data[3] = 4; data[5] = 0;
   memset(&art, 0, sizeof(art)); data[14] = 128;
   CHECK(task_image_art_scan(&art, data, 58, 58) == -1, "invalid syncsafe frame length rejected");
   task_image_art_free(&art);
   memset(data, 0, sizeof(data)); memcpy(data, "ID3\3", 4); data[5] = 64;
   art_put_sync(data + 6, 4); put_be32(data + 10, 0xffffffffu);
   memset(&art, 0, sizeof(art));
   CHECK(task_image_art_scan(&art, data, 14, 14) == -1, "overflowing ID3 extended header rejected");
   task_image_art_free(&art);
   memset(data, 0, sizeof(data)); put_be32(data, 16); memcpy(data + 4, "ftypM4A ", 8);
   put_be32(data + 16, 1); memcpy(data + 20, "moov", 4); memset(data + 24, 255, 8);
   memset(&art, 0, sizeof(art));
   do { result = task_image_art_scan(&art, data, 32, 32); } while (result == 2);
   CHECK(result == -1, "overflowing extended MP4 atom rejected");
   task_image_art_free(&art);
   /* Deterministic malformed metadata must terminate without leaking scratch. */
   for (i = 0; i < 4000; i++)
   {
      size_t j, len = 4 + i % 253, at = 0;
      unsigned random = (unsigned)i + 1;
      for (j = 0; j < len; j++) { random = random * 1664525u + 1013904223u; data[j] = (uint8_t)(random >> 24); }
      if (i % 3 == 0) memcpy(data, "ID3", 3);
      else if (i % 3 == 1) memcpy(data, "OggS", 4);
      else if (len >= 8) memcpy(data + 4, "ftyp", 4);
      memset(&art, 0, sizeof(art));
      do { result = task_image_art_scan(&art, data, len, len); } while (result == 2 && ++at < 1000);
      if (at >= 1000) bounded = false;
      task_image_art_free(&art);
   }
   CHECK(bounded, "malformed metadata makes bounded progress");
}

#ifdef HAVE_COMPRESSION
/* A stored PNG at an odd offset exercises a byte-aligned mapping. */
static void check_archive_set(const uint8_t *png, size_t n)
{
   const char *paths[] = { "slice.zip#a.png", "slice_fixture.png",
      "slice.zip#missing.png", "slice.zip#a.png" };
   uint8_t local[35] = { 'P', 'K', 3, 4, 20 };
   uint8_t central[51] = { 'P', 'K', 1, 2, 20, 0, 20 };
   uint8_t end[22] = { 'P', 'K', 5, 6, 0, 0, 0, 0, 1, 0, 1, 0 };
   FILE *f = fopen("slice.zip", "wb");
   if (!f)
   {
      CHECK(false, "create ZIP fixture");
      return;
   }
   art_put_le32(local + 14, encoding_crc32(0, png, n));
   art_put_le32(local + 18, (uint32_t)n);
   art_put_le32(local + 22, (uint32_t)n);
   local[26] = 5;
   memcpy(local + 30, "a.png", 5);
   memcpy(central + 16, local + 14, 14);
   memcpy(central + 46, "a.png", 5);
   art_put_le32(end + 12, sizeof(central));
   art_put_le32(end + 16, (uint32_t)(sizeof(local) + n));
   fwrite(local, 1, sizeof(local), f);
   fwrite(png, 1, n, f);
   fwrite(central, 1, sizeof(central), f);
   fwrite(end, 1, sizeof(end), f);
   fclose(f);
   set_seen = set_good = set_null = set_probe_still = 0;
   CHECK(task_push_image_load_set(paths, NULL, 4, TASK_IMAGE_LOAD_BORROW_PATHS,
         0, 0, set_item_cb, 90), "mixed ZIP and plain image set queued");
   set_pump();
   CHECK(set_seen == 4 && set_good == 3 && set_null == 1 && set_probe_still == 3,
         "stored ZIP images and plain files decode alongside a missing member");
   remove("slice.zip");
}
#endif

static void music_art_formats(void)
{
   const char *paths[] = { "slice_id3_2_0.mp3", "slice_id3_3_0.mp3", "slice_id3_4_0.mp3",
      "slice_id3_2_1.mp3", "slice_id3_3_1.mp3", "slice_id3_4_1.mp3",
      "slice_head.m4a", "slice_tail.m4a", "slice_art.ogg", "slice_art.opus", "slice_legacy.opus", "slice_icon.xex" };
   FILE *f = fopen("slice_fixture.png", "rb");
   uint8_t *png;
   long n;
   size_t i;
   if (!f) { CHECK(false, "PNG fixture exists"); return; }
   fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
   png = (uint8_t*)malloc((size_t)n);
   if (!png) { fclose(f); CHECK(false, "fixture allocation"); return; }
   CHECK(fread(png, 1, (size_t)n, f) == (size_t)n, "read PNG fixture"); fclose(f);
#ifdef HAVE_COMPRESSION
   check_archive_set(png, (size_t)n);
#endif
   for (i = 2; i <= 4; i++)
   {
      CHECK(art_write_id3(png, (size_t)n, (unsigned)i, false), "ID3 fixture");
      CHECK(art_write_id3(png, (size_t)n, (unsigned)i, true), "unsynchronised ID3 fixture");
   }
   CHECK(art_write_m4a(png, (size_t)n, false) && art_write_m4a(png, (size_t)n, true), "M4A head/tail fixtures");
   CHECK(art_write_ogg(png, (size_t)n, false, false) && art_write_ogg(png, (size_t)n, true, false)
         && art_write_ogg(png, (size_t)n, true, true), "multi-page Ogg artwork fixtures");
   free(png);
   for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
   {
      cb_done = cb_bad_image = 0;
      CHECK(task_push_image_load(paths[i], false, 0, 0, image_loaded_cb, (void*)1), paths[i]);
      pump_and_measure(1, 0, NULL);
      CHECK(cb_done == 1 && cb_bad_image == 0, paths[i]);
      if (i != 7)
      {
         long metadata;
         f = fopen(paths[i], "rb");
         fseek(f, 0, SEEK_END); metadata = ftell(f) - 8 * 1024 * 1024 - 1; fclose(f);
         CHECK(art_read <= (size_t)metadata + 65536,
               "metadata decoding stops reads before the file tail");
      }
   }
   set_seen = set_good = set_null = set_probe_still = 0;
   CHECK(task_push_image_load_set(paths, NULL, 12, 0, 0, 0, set_item_cb, 89), "all artwork formats batched");
   set_pump();
   CHECK(set_seen == 12 && set_good == 12 && set_null == 0, "all batched artwork formats decode");
   for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) remove(paths[i]);
}

int main(void)
{
   if (!write_fixture_png("slice_fixture.png"))
   {
      printf("FAIL: could not write fixture\n");
      return 1;
   }

   xex_art_parser();
   flac_art_parser();
   CHECK(write_flac_art(), "embedded artwork fixtures created");
   task_queue_init(false, NULL);   /* the regular gather is the unit */

   /* ---- eight concurrent decodes: bounded, not multiplied ---- */
   {
      retro_time_t worst;
      int i;
      cb_done      = 0;
      cb_bad_image = 0;
      for (i = 0; i < 8; i++)
         CHECK(task_push_image_load_ex("slice_fixture.png",
               i & 1 ? TASK_IMAGE_LOAD_BORROW_PATHS : 0,
               0, 0, image_loaded_cb, NULL),
               "image load queued");
      worst = pump_and_measure(8, 2, NULL);
      printf("info: worst decode gather with 8 tasks: %ld fake usec "
             "(frame is %d)\n", (long)worst, FRAME_USEC);
      CHECK(worst > 0, "decode gathers observed");
      /* pre-fix, and the period==allowance variant, both cost about
       * 8 * FRAME_USEC here; the shared window costs about one
       * allowance plus a floor iteration per task */
      CHECK(worst < (retro_time_t)3 * FRAME_USEC,
            "8-task gather bounded by the shared window, not 8 frames");
      CHECK(cb_done == 8, "all eight loads completed");
      CHECK(cb_bad_image == 0,
            "every delivered image has correct dimensions and pixels");
   }

   /* ---- a single decode keeps its full per-gather allowance ---- */
   {
      retro_time_t worst;
      cb_done      = 0;
      cb_bad_image = 0;
      {
         char path[] = "slice_fixture.png";
         CHECK(task_push_image_load(path, false, 0, 0, image_loaded_cb, NULL),
               "single image load queued");
         path[0] = 0;
      }
      worst = pump_and_measure(1, 2, NULL);
      printf("info: worst decode gather with 1 task: %ld fake usec\n",
            (long)worst);
      CHECK(worst >= (retro_time_t)FRAME_USEC,
            "single task still consumes a full frame_duration per gather");
      CHECK(worst < (retro_time_t)2 * FRAME_USEC,
            "single task does not exceed its allowance");
      CHECK(cb_done == 1, "single load completed");
      CHECK(cb_bad_image == 0, "single load decoded correctly");
   }

   /* ---- a set: every file to its callback, in order ---- */
   {
      char first[] = "slice_fixture.png";
      const char *paths[4] = { first, "slice_fixture.png",
         "no_such_file.png", "slice_fixture.png" };
      void *uds[4] = { (void*)0, (void*)1, (void*)2, (void*)3 };
      uint64_t tag = 0;
      task_finder_data_t find;
      set_seen = set_good = set_null = set_probe_still = 0;
      CHECK(task_push_image_load_set(paths, uds, 4, 0, 0, 0,
            set_item_cb, 42), "image set queued");
      first[0] = 0; /* The queued set owns its copy. */
      paths[0] = "slice_fixture.png";
      set_pump();
      CHECK(set_seen == 4 && set_order[0] == 0 && set_order[1] == 1
            && set_order[2] == 2 && set_order[3] == 3,
            "a set calls back once per file, in order");
      CHECK(set_good == 3 && set_null == 1,
            "a set's images decode, an unreadable file comes back empty");
      CHECK(set_probe_still == 3, "a set gives the still PNG verdict");

      set_seen = set_good = set_null = set_probe_still = 0;
      CHECK(task_push_image_load_set(paths, uds, 4,
            TASK_IMAGE_LOAD_BORROW_PATHS, 0, 0, set_item_cb, 43),
            "image set queued with borrowed strings");
      paths[0] = NULL;
      set_pump();
      CHECK(set_seen == 4 && set_good == 3 && set_null == 1
            && set_probe_still == 3, "borrowed strings outlive the path array");
      paths[0] = "slice_fixture.png";

      set_seen = set_good = set_null = 0;
      CHECK(task_push_image_load_set(paths, uds, 4, TASK_IMAGE_LOAD_BORROW_IMAGES,
            0, 0, set_borrow_cb, 44), "inline image set with copied paths");
      set_pump();
      CHECK(set_good == 3 && set_null == 1, "inline results survive until callback");

      /* cancelled before it runs: every file back, empty */
      set_seen = set_good = set_null = 0;
      CHECK(task_push_image_load_set(paths, uds, 4, TASK_IMAGE_LOAD_BORROW_PATHS,
            0, 0, set_item_cb, 77), "second image set queued");
      find.func     = set_cancel_finder;
      find.userdata = NULL;
      task_queue_find(&find);
      set_pump();
      CHECK(set_seen == 4 && set_null == 4,
            "a cancelled set calls back for every file, with nothing");
      CHECK(!task_image_set_tag(NULL, &tag), "a set tag is only a set's");
   }

   cb_done = cb_bad_image = 0;
   /* Leave the inline result untouched for task cleanup. Exercise both
    * the trailing path and the optional artwork scanner. */
   CHECK(task_push_image_load_ex("slice_fixture.png", TASK_IMAGE_LOAD_BORROW_IMAGES,
            0, 0, image_loaded_cb, (void*)2), "inline PNG queued");
   CHECK(task_push_image_load_ex("slice_art.flac",
            TASK_IMAGE_LOAD_BORROW_PATHS | TASK_IMAGE_LOAD_BORROW_IMAGES,
            0, 0, image_loaded_cb, (void*)2), "inline artwork queued");
   pump_and_measure(2, 0, NULL);
   CHECK(cb_done == 2 && cb_bad_image == 0, "single inline results survive until callback");
   cb_done = cb_bad_image = 0;
   CHECK(!task_push_image_load("slice_audio.wav", false, 0, 0, image_loaded_cb, NULL),
         "unsupported artwork does not queue an audio-file read");
   CHECK(task_push_image_load("slice_art.flac", false, 0, 0, image_loaded_cb, (void*)1),
         "embedded artwork load queued");
   pump_and_measure(1, 0, NULL);
   CHECK(cb_done == 1 && cb_bad_image == 0, "single artwork task decodes the embedded PNG");
   CHECK(art_read < art_total / 2, "artwork load never reads the audio tail");
   cb_done = cb_bad_image = 0;
   CHECK(task_push_image_load_ex("slice_art.flac", TASK_IMAGE_LOAD_BORROW_PATHS,
            0, 0, image_loaded_cb, (void*)1), "borrowed artwork load queued");
   pump_and_measure(1, 0, NULL);
   CHECK(cb_done == 1 && cb_bad_image == 0,
         "artwork scanner works without trailing path storage");
   {
      const char *paths[4] = { "slice_art.flac", "slice_no_art.flac",
         "slice_art.flac", "no_such_file.flac" };
      set_seen = set_good = set_null = set_probe_still = 0;
      CHECK(task_push_image_load_set(paths, NULL, 4, 0, 0, 0, set_item_cb, 88),
            "embedded artwork set queued");
      set_pump();
      CHECK(set_seen == 4 && set_good == 2 && set_null == 2,
            "batched artwork decodes; missing artwork stays empty");
   }
   art_parser_edges();
   music_art_formats();
   task_queue_deinit();
   remove("slice_fixture.png");
   remove("slice_art.flac"); remove("slice_no_art.flac");

   if (test_fails)
   {
      printf("== %d FAILURES ==\n", test_fails);
      return 1;
   }
   printf("== image_decode_slice_test: all tests pass ==\n");
   return 0;
}
