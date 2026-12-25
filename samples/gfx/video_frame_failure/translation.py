#!/usr/bin/env python3
"""Check production translation ownership transfer and snapshot bounds."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
s = (root / 'tasks/task_translation.c').read_text()
start = s.index('struct translation_sw_ctx\n')
end = s.index('\nbool run_translation_service(', start)
callback = s[start:end]
start = s.index('         if (VIDEO_SCALE_W(vp.dims) >=')
end = s.index('\n      }\n      else', start)
transfer = s[start:end]
response = s[s.index('typedef struct translation_response\n'):s.index('typedef struct translation_driver\n')]
start = s.index('/* Context passed through HTTP task for callback */')
http = s[start:s.index('\n}', s.index('static void handle_translation_cb(', start)) + 2]
request = s[s.index('static const char translation_prefix[]'):s.rindex('static bool http_translate(')]
program = r'''
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <gfx/video_frame.h>
#include "gfx/video_defines.h"
#include <formats/rjson.h>
#include <encodings/base64.h>
typedef void retro_task_t;
typedef struct { char *data; size_t len; } http_transfer_data_t;
typedef struct { int ai_service_auto; } access_state_t;
static access_state_t access_state;
#define access_state_get_ptr() (&access_state)
#define RARCH_ERR(...) ((void)0)
#define string_is_equal(a,b) (!strcmp((a),(b)))
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#endif
''' + response + r'''
static int callbacks;
static void handle_translation_response_notify(translation_response_t *r, void *u)
{
   http_transfer_data_t *body = (http_transfer_data_t*)u;
   uintptr_t start = (uintptr_t)body->data;
   assert((uintptr_t)r->image_data - start < body->len);
   assert((uintptr_t)r->sound_data - start < body->len);
   assert((uintptr_t)r->text - start < body->len);
   assert(r->image_size == 5 && !memcmp(r->image_data, "image", 5));
   assert(r->sound_size == 4 && !memcmp(r->sound_data, "wave", 4));
   assert(!strcmp(r->text, "hello\nworld") && !strcmp(r->key_presses, "a b"));
   assert(r->auto_translate && !strcmp(r->error, "No text found."));
   callbacks++;
}
static void translation_notify(void *u, const char *text, const char *error)
{
   assert(!text && error);
   callbacks++;
}
''' + http + request + r'''
static char *make_request(const uint8_t *bytes, size_t len, const char *system_id,
      const char *label, bool paused, uint16_t held, size_t *n)
{
   size_t prefix = sizeof(translation_prefix) - 1;
   uint8_t *storage = (uint8_t*)malloc(prefix + len);
   assert(storage);
   memcpy(storage + prefix, bytes, len);
   return translation_request_body(storage, prefix + len, len,
         system_id, label, paused, held, n);
}

static void check_request(void)
{
   static const uint8_t bytes[] = { 0, 1, 2, 3 };
   static const char expected[] = "{ \"image\": \"AAECAw==\", \"label\": \"core__Game\""
      ", \"state\": { \"paused\": 1, \"b\": 1, \"y\": 0, \"select\": 1, \"start\": 0"
      ", \"up\": 1, \"down\": 0, \"left\": 1, \"right\": 0"
      ", \"a\": 1, \"x\": 0, \"l\": 1, \"r\": 0"
      ", \"l2\": 1, \"r2\": 0, \"l3\": 1, \"r3\": 1 } }";
   size_t n;
   char *body = make_request(bytes, 4, "core", "Game", true, 0xd555, &n);
   assert(body && n == sizeof(expected) - 1 && !strcmp(body, expected));
   free(body);
   body = make_request(bytes, 3, NULL, NULL, false, 0, &n);
   assert(body && n == strlen(body) && !strstr(body, "label")
         && strstr(body, "\"paused\": 0") && !strstr(body, ": 1"));
   free(body);
   body = make_request(bytes, 2, "c\\ore", "a\"b\n</", false, 0, &n);
   assert(body && n == strlen(body) && strstr(body, "\"label\": \"c\\\\ore__a\\\"b\\n<\\/\""));
   free(body);
   {
      char input[256], out[1537];
      size_t i, len;
      int expected_len;
      rjsonwriter_t *writer = rjsonwriter_open_memory();
      const char *expected_raw;
      assert(writer);
      for (i = 0; i < sizeof(input); i++)
         input[i] = (char)i;
      rjsonwriter_raw_string_len(writer, input, sizeof(input));
      expected_raw = rjsonwriter_get_memory_buffer(writer, &expected_len);
      len = rjson_escape_string_into(NULL, sizeof(out), input, sizeof(input));
      assert(expected_raw && len == (size_t)expected_len);
      memset(out, 0x55, sizeof(out));
      assert(rjson_escape_string_into(out, len - 1, input, sizeof(input)) == (size_t)-1);
      assert(out[len - 1] == 0x55);
      assert(rjson_escape_string_into(out, len, input, sizeof(input)) == len);
      assert(out[len] == 0x55 && !memcmp(out, expected_raw, len));
      assert(!memcmp(out, "\\u0000\\u0001", 12));
      rjsonwriter_free(writer);
   }
   {
      uint8_t pixels[4096];
      size_t prefix = sizeof(translation_prefix) - 1;
      unsigned i;
      for (i = 0; i < sizeof(pixels); i++)
         pixels[i] = (uint8_t)(i * 13);
      body = make_request(pixels, sizeof(pixels), "core", "Game", true, 7, &n);
      assert(body);
      for (i = 0; i < 3; i++)
      {
         size_t cap = n + 1 + (i == 2 ? 4096 : i);
         size_t written;
         uint8_t *storage = (uint8_t*)malloc(cap);
         char *reused;
         assert(storage);
         memcpy(storage + prefix, pixels, sizeof(pixels));
         reused = translation_request_body(storage, cap, sizeof(pixels),
               "core", "Game", true, 7, &written);
         assert(reused && written == n && !memcmp(reused, body, n + 1));
         if (i < 2)
            assert(reused == (char*)storage);
         free(reused);
      }
      free(body);
      assert(!translation_request_body((uint8_t*)malloc(16), 16, INT_MAX,
               NULL, NULL, false, 0, &n));
   }
}
static void check_large_image(translation_response_t *r, void *u)
{
   http_transfer_data_t *body = (http_transfer_data_t*)u;
   const unsigned char *image = (const unsigned char*)r->image_data;
   size_t i;
   assert(r->image_size == 3 * 65536 && !strcmp(r->text, "after"));
   assert((uintptr_t)image - (uintptr_t)body->data <= body->len - r->image_size);
   for (i = 0; i < r->image_size; i++)
      assert(!image[i]);
   callbacks++;
}
static void check_response(void)
{
   char bytes[] = "{\"text\":\"old\",\"image\":\"aW1hZ2U=\",\"text\":\"hello\\nworld\","
      "\"sound\":\"d2F2ZQ\\u003d=\",\"auto\":\"auto\",\"press\":\"a\\u0020b\","
      "\"error\":\"No text found.\"}";
   http_transfer_data_t body;
   unsigned i;
   body.data = bytes;
   body.len = sizeof(bytes) - 1;
   for (i = 0; i < 3; i++)
   {
      http_translate_ctx_t *ctx = (http_translate_ctx_t*)malloc(sizeof(*ctx));
      assert(ctx);
      ctx->callback = handle_translation_response_notify;
      ctx->userdata = &body;
      handle_translation_cb(NULL, &body, ctx, i == 2 ? "error" : NULL);
      body.len = 0;
      assert(callbacks == (int)i + 1);
   }
   {
      static const char prefix[] = "{\"image\":\"";
      static const char suffix[] = "\",\"text\":\"after\"}";
      http_translate_ctx_t *ctx = (http_translate_ctx_t*)malloc(sizeof(*ctx));
      body.len = sizeof(prefix) - 1 + 4 * 65536 + sizeof(suffix) - 1;
      body.data = (char*)malloc(body.len);
      assert(ctx && body.data);
      memcpy(body.data, prefix, sizeof(prefix) - 1);
      memset(body.data + sizeof(prefix) - 1, 'A', 4 * 65536);
      memcpy(body.data + body.len - sizeof(suffix) + 1, suffix, sizeof(suffix) - 1);
      ctx->callback = check_large_image;
      ctx->userdata = &body;
      handle_translation_cb(NULL, &body, ctx, NULL);
      assert(callbacks == 4);
      free(body.data);
   }
}
''' + callback + r'''
static bool transfer_test(uint8_t **out, uint8_t **prev, unsigned input_dims, unsigned dims)
{
   struct { unsigned dims; } vp;
   struct scaler_ctx context;
   struct scaler_ctx *scaler = &context;
   uint8_t *bit24_image = NULL;
   uint8_t *bit24_image_prev = *prev;
   bool result = true;
   memset(&context, 0, sizeof(context));
   vp.dims = input_dims;
''' + transfer + r'''
   goto done;
finish:
   result = false;
done:
   *out = bit24_image;
   *prev = bit24_image_prev;
   scaler_ctx_gen_reset(scaler);
   return result;
}
int main(void)
{
   struct scaler_ctx scaler;
   struct translation_sw_ctx ctx;
   uint32_t pixels[16];
   uint8_t output[50];
   uint8_t *owned, *out, *prev;
   unsigned i;
   memset(&scaler, 0, sizeof(scaler));
   scaler.in_fmt = SCALER_FMT_ARGB8888;
   ctx.scaler = &scaler;
   ctx.dst = output + 1;
   ctx.dims = VIDEO_SCALE_PACK(4, 4);
   ctx.success = false;
   memset(output, 0xa5, sizeof(output));
   memset(pixels, 0, sizeof(pixels));
   translation_sw_convert_cb(&ctx, pixels, VIDEO_SCALE_PACK(8, 8), 32);
   assert(!ctx.success);
   for (i = 0; i < sizeof(output); i++) assert(output[i] == 0xa5);
   translation_sw_convert_cb(&ctx, pixels, ctx.dims, 16);
   assert(ctx.success && output[0] == 0xa5 && output[49] == 0xa5);
   scaler_ctx_gen_reset(&scaler);
   {
      unsigned w, h, x, y;
      for (w = 1; w <= 17; w++)
         for (h = 1; h <= 13; h++)
         {
            unsigned iw = 17, ih = 13;
            unsigned step_x = (iw << 16) / w, step_y = (ih << 16) / h;
            owned = (uint8_t*)malloc(iw * ih * 3);
            assert(owned);
            for (i = 0; i < iw * ih * 3; i++)
               owned[i] = (uint8_t)(i * 137 + i / 7);
            prev = owned;
            assert(transfer_test(&out, &prev, VIDEO_SCALE_PACK(iw, ih),
                     VIDEO_SCALE_PACK(w, h)));
            assert(out == owned && !prev);
            for (y = 0; y < h; y++)
               for (x = 0; x < w; x++)
               {
                  unsigned sx = (((iw << 15) / w) + step_x * x) >> 16;
                  unsigned sy = (((ih << 15) / h) + step_y * y) >> 16;
                  unsigned src = (sy * iw + sx) * 3;
                  for (i = 0; i < 3; i++)
                     assert(out[(y * w + x) * 3 + i] ==
                           (uint8_t)((src + i) * 137 + (src + i) / 7));
               }
            free(out);
         }
   }
   prev = (uint8_t*)calloc(48, 1);
   assert(prev);
   assert(transfer_test(&out, &prev, VIDEO_SCALE_PACK(4, 4), VIDEO_SCALE_PACK(8, 8)));
   assert(out && !prev);
   free(out);
   check_request();
   check_response();
   puts("PASS: translation snapshot bounds and zero-copy readback ownership transfer");
   return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='translation-frame-') as tmp:
    tmp = Path(tmp)
    src = tmp / 'test.c'
    src.write_text(program)
    exe = tmp / 'translation_test.exe'
    lrc = root / 'libretro-common'
    cmd = shlex.split(os.environ.get('CC', 'cc')) + [
        '-std=gnu89', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wdeclaration-after-statement', '-I'+str(root), '-I'+str(lrc/'include'),
        str(src)]
    cmd += [str(lrc/'gfx/scaler'/f) for f in ('scaler.c','scaler_int.c','pixconv.c','scaler_filter.c')]
    cmd += [str(lrc/'string/rstrtod.c'),
            str(lrc/'formats/json/rjson.c'), str(lrc/'encodings/encoding_base64.c')]
    cmd += ['-lm', '-o', str(exe)]
    subprocess.run(cmd, check=True)
    subprocess.run(shlex.split(os.environ.get('RUNNER', '')) + [str(exe)], check=True)
