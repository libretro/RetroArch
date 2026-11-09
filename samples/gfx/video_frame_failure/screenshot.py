#!/usr/bin/env python3
"""Exercise production screenshot snapshot, rotation and ownership code,
and the screenshot task's dropped state thumbnails."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
source = Path(os.environ.get('SCREENSHOT_SOURCE', root / 'tasks/task_screenshot.c')).read_text()
start = source.find('static INLINE void screenshot_copy_pixel(')
if start < 0:
    start = source.index('static void screenshot_rotate(')
rotate = source[start:source.index('\n/* Take frame bottom-up. */', start)]
start = source.index('struct ss_raw_copy\n')
snapshot = source[start:source.index('\nstatic bool take_screenshot_choice(', start)]
start = source.index('static void screenshot_png_callback_image(')
callback_image = source[start:source.index('\n}', start) + 2]
program = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <boolean.h>
#include <retro_inline.h>
#include <libretro.h>
#include "gfx/video_defines.h"
typedef struct { int unused; } video_driver_state_t;
typedef struct { unsigned rotation; } rarch_system_info_t;
typedef struct { rarch_system_info_t system; } runloop_state_t;
typedef void (*retro_task_callback_t)(void*, void*, void*, const char*);
struct rpng_hdr_metadata;
static runloop_state_t runloop;
static runloop_state_t *runloop_state_get_ptr(void) { return &runloop; }
static void video_driver_cached_frame_read(void*, void (*)(void*, const void*, unsigned, size_t));
static bool screenshot_dump(const char*, const char*, const void*, unsigned, int,
      bool, void*, bool, uint32_t, bool, bool, unsigned,
      const struct rpng_hdr_metadata*, unsigned, bool, retro_task_callback_t, void*);
static void *snapshot_malloc(size_t);
static void *snapshot_calloc(size_t, size_t);
static void snapshot_free(void*);
#define malloc snapshot_malloc
#define calloc snapshot_calloc
#define free snapshot_free
''' + rotate + snapshot + r'''
#undef malloc
#undef calloc
#undef free
static unsigned failures, calls, dump_calls;
static int budget = -1, dump_ok = 1, poison = 1;
static size_t live_bytes, peak_bytes;
static struct { void *ptr; size_t size; } allocations[4];
static uint8_t *input;
static size_t input_size, input_pitch;
static unsigned input_dims, output_dims;
static unsigned format_override = RETRO_PIXEL_FORMAT_UNKNOWN;
static int output_pitch;
static void *owned;
static volatile uint32_t checksum;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s\n", msg); failures++; } } while (0)
static void *snapshot_malloc(size_t size)
{
   unsigned i;
   void *p;
   calls++;
   if (budget == 0) return NULL;
   if (budget > 0) budget--;
   p = malloc(size);
   assert(p);
   for (i = 0; i < 4; i++)
      if (!allocations[i].ptr)
      {
         allocations[i].ptr = p;
         allocations[i].size = size;
         live_bytes += size;
         if (live_bytes > peak_bytes) peak_bytes = live_bytes;
         return p;
      }
   abort();
   return NULL;
}
static void *snapshot_calloc(size_t count, size_t size)
{
   void *p = snapshot_malloc(count * size);
   if (p) memset(p, 0, count * size);
   return p;
}
static void snapshot_free(void *p)
{
   unsigned i;
   if (!p) return;
   for (i = 0; i < 4; i++)
      if (allocations[i].ptr == p)
      {
         live_bytes -= allocations[i].size;
         allocations[i].ptr = NULL;
         free(p);
         return;
      }
   abort();
}
static void video_driver_cached_frame_read(void *ud,
      void (*cb)(void*, const void*, unsigned, size_t))
{
   cb(ud, input, input_dims, input_pitch);
   if (poison && input) memset(input, 0xee, input_size);
}
static bool screenshot_dump(const char *dir, const char *name, const void *frame,
      unsigned dims, int pitch, bool bgr, void *userbuf, bool savestate,
      uint32_t flags, bool fullpath, bool threaded, unsigned fmt,
      const struct rpng_hdr_metadata *hdr, unsigned frame_max, bool want_image,
      retro_task_callback_t cb, void *ud)
{
   dump_calls++;
   CHECK(threaded, "snapshot lost deferred-task flag");
   CHECK(frame == (uint8_t*)userbuf + (VIDEO_SCALE_H(dims) - 1) * (size_t)-pitch,
         "snapshot does not point at its last row");
   if (!dump_ok) return false;
   owned = userbuf;
   output_dims = dims;
   output_pitch = pitch;
   return true;
}
static uint32_t pixel(unsigned x, unsigned y) { return 0xa5a50000u ^ (y * 257 + x); }
static void reset(void)
{
   CHECK(!live_bytes && !owned, "previous snapshot leaked");
   calls = dump_calls = 0;
   peak_bytes = 0;
}
static bool capture(unsigned bpp)
{
   return take_screenshot_raw(NULL, "", "", false, 0, false, true,
         format_override != RETRO_PIXEL_FORMAT_UNKNOWN ? format_override
            : (bpp == 4 ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565),
         0, false, NULL, NULL);
}
static void lane(unsigned w, unsigned h, unsigned bpp, unsigned padding,
      unsigned rotation, int fail_alloc, int fail_dump, int full_last_row)
{
   unsigned x, y, ow = w, oh = h;
   bool ret;
   reset();
   input_pitch = (size_t)w * bpp + padding;
   input_size = input_pitch * (h - 1) + w * bpp;
   if (full_last_row) input_size = input_pitch * h;
   input = (uint8_t*)malloc(input_size);
   assert(input);
   memset(input, 0xa5, input_size);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         uint32_t p = pixel(x, y);
         uint16_t p16 = (uint16_t)p;
         memcpy(input + y * input_pitch + x * bpp, bpp == 4 ? (void*)&p : (void*)&p16, bpp);
      }
   input_dims = VIDEO_SCALE_PACK(w, h);
   runloop.system.rotation = rotation;
   budget = fail_alloc ? 0 : (full_last_row ? -1 : 1);
   dump_ok = !fail_dump;
   ret = capture(bpp);
   budget = -1;
   CHECK(ret == (!fail_alloc && !fail_dump), "snapshot return/ownership mismatch");
   if (fail_alloc || fail_dump)
      CHECK(!live_bytes && !owned, "failed snapshot leaked");
   else if (ret)
   {
      if (rotation == VIDEO_ROTATION_90_DEG || rotation == VIDEO_ROTATION_270_DEG)
      { ow = h; oh = w; }
      CHECK(calls == 1, "snapshot allocated a second frame");
      CHECK(live_bytes == (size_t)w * h * bpp, "snapshot retained row padding");
      CHECK(output_dims == VIDEO_SCALE_PACK(ow, oh), "snapshot rotation dimensions");
      CHECK(output_pitch == -(int)(ow * bpp), "snapshot rotation stride");
      if (output_dims == VIDEO_SCALE_PACK(ow, oh) && output_pitch == -(int)(ow * bpp))
         for (y = 0; y < oh; y++)
            for (x = 0; x < ow; x++)
            {
               unsigned sx = x, sy = y;
               uint32_t got = 0, want;
               if (rotation == VIDEO_ROTATION_90_DEG) { sx = w - 1 - y; sy = x; }
               if (rotation == VIDEO_ROTATION_180_DEG) { sx = w - 1 - x; sy = h - 1 - y; }
               if (rotation == VIDEO_ROTATION_270_DEG) { sx = y; sy = h - 1 - x; }
               want = pixel(sx, sy);
               if (bpp == 4) memcpy(&got, (uint8_t*)owned + ((size_t)y * ow + x) * 4, 4);
               else { uint16_t p; memcpy(&p, (uint8_t*)owned + ((size_t)y * ow + x) * 2, 2); got = p; want &= 0xffff; }
               CHECK(got == want, "snapshot pixels/borrow lifetime");
            }
      snapshot_free(owned);
      owned = NULL;
   }
   free(input);
   input = NULL;
}
/* The task can reuse its source only after the encoder has finished. */
typedef struct {
   char filename[8];
   int pitch;
   unsigned dims;
   void *userbuf;
   char *image_b64;
   int image_b64_len;
} screenshot_task_state_t;
typedef int RFILE;
#define SCREENSHOT_IMAGE_MAX 16
static int file, opens, closes, reads, mapped, short_read;
static const char file_bytes[] = "image";
static const void *encoded_from;
static RFILE *filestream_open(const char *path, unsigned mode, unsigned hint)
{
   opens++;
   return &file;
}
static void filestream_close(RFILE *f) { closes++; }
static int64_t filestream_get_size(RFILE *f) { return 5; }
static const uint8_t *filestream_get_mapped_ptr(RFILE *f, int64_t *len)
{
   *len = mapped ? 5 : 0;
   return mapped ? (const uint8_t*)file_bytes : NULL;
}
static int64_t filestream_read(RFILE *f, void *dst, int64_t len)
{
   reads++;
   assert(len == 5);
   memcpy(dst, file_bytes, 5);
   return short_read ? 4 : 5;
}
static size_t base64_inplace(unsigned char *buf, size_t len, size_t capacity)
{
   assert(len == 5 && capacity == 9 && !memcmp(buf, file_bytes, 5));
   memcpy(buf, "aW1hZ2U=", 9);
   return 8;
}
static char *base64(const void *src, int len, int *out_len)
{
   assert(len == 5 && !memcmp(src, file_bytes, 5));
   encoded_from = src;
   *out_len = 8;
   return (char*)"aW1hZ2U=";
}
#define malloc snapshot_malloc
#define free snapshot_free
''' + callback_image + r'''
#undef malloc
#undef free
static void callback_storage(void)
{
   uint8_t pixels[6];
   screenshot_task_state_t state;
   memset(&state, 0, sizeof(state));
   state.pitch = -3;
   state.dims = VIDEO_SCALE_PACK(1, 2);
   state.userbuf = pixels;
   reset();
   screenshot_png_callback_image(&state, SCREENSHOT_IMAGE_MAX + 1);
   CHECK(!opens && !calls, "oversized PNG was reopened");
   mapped = 1;
   screenshot_png_callback_image(&state, 5);
   CHECK(!reads && !calls && encoded_from == file_bytes, "mapped PNG copied");
   mapped = 0;
   screenshot_png_callback_image(&state, -1);
   CHECK(reads == 1 && !calls && encoded_from == pixels, "source not reused");
   state.dims = VIDEO_SCALE_PACK(1, 1);
   screenshot_png_callback_image(&state, 5);
   CHECK(calls == 1 && live_bytes == 9 && reads == 2 && state.image_b64
         && !strcmp(state.image_b64, "aW1hZ2U=") && state.image_b64_len == 8,
         "small source fallback did not reuse callback allocation");
   snapshot_free(state.image_b64);
   state.image_b64 = NULL;
   budget = 0;
   screenshot_png_callback_image(&state, 5);
   CHECK(!state.image_b64 && !live_bytes && reads == 2, "callback allocation failure");
   budget = -1;
   short_read = 1;
   state.image_b64 = NULL;
   screenshot_png_callback_image(&state, 5);
   CHECK(!state.image_b64 && !live_bytes && opens == closes, "short PNG read");
}
static void invalid(void)
{
   uint8_t data[8];
   unsigned i;
   reset();
   input = data;
   input_size = sizeof(data);
   poison = 0;
   for (i = 0; i < 4; i++)
   {
      input_dims = VIDEO_SCALE_PACK(i == 0 ? 0 : 2, 2);
      input_pitch = i == 1 ? 0 : (i == 2 ? 7 : (size_t)-1);
      CHECK(!capture(4) && !calls && !dump_calls, "invalid snapshot layout accepted");
   }
   if (sizeof(size_t) == 4)
   {
      input_dims = VIDEO_SCALE_PACK(65535, 65535);
      input_pitch = 65535 * 4;
      CHECK(!capture(4) && !calls && !dump_calls, "snapshot allocation size overflow");
   }
   input_dims = VIDEO_SCALE_PACK(2, 2);
   input = NULL;
   input_pitch = 8;
   CHECK(!capture(4) && !calls && !dump_calls, "missing snapshot accepted");
   input = data;
   format_override = RETRO_PIXEL_FORMAT_SCRGB_RGBA16F;
   CHECK(!capture(4) && !calls && !dump_calls, "unsupported raw format accepted");
   format_override = RETRO_PIXEL_FORMAT_UNKNOWN;
   input = NULL;
   poison = 1;
}
static void bench(void)
{
   unsigned bpp, r, i;
   size_t j;
   poison = 0;
   for (bpp = 2; bpp <= 4; bpp += 2)
   {
      input_dims = VIDEO_SCALE_PACK(3840, 2160);
      input_pitch = 3840 * bpp;
      input_size = input_pitch * 2160;
      input = (uint8_t*)calloc(1, input_size);
      assert(input);
      for (j = 0; j < input_size; j++)
         input[j] = (uint8_t)(j * 37 + j / 257);
      for (r = 0; r < 4; r++)
      {
         clock_t begin = clock();
         size_t peak = 0;
         unsigned count = 0;
         runloop.system.rotation = r;
         for (i = 0; i < 5; i++)
         {
            reset();
            assert(capture(bpp));
            checksum += ((uint8_t*)owned)[0] + ((uint8_t*)owned)[input_size - 1];
            peak = peak_bytes; count = calls;
            snapshot_free(owned); owned = NULL;
         }
         printf("4K bpp=%u rotation=%u: %.3f ms, peak=%lu bytes, allocations=%u\n", bpp, r,
               1000.0 * (clock() - begin) / CLOCKS_PER_SEC / 5, (unsigned long)peak, count);
      }
      free(input); input = NULL;
   }
}
int main(int argc, char **argv)
{
   static const unsigned sizes[][2] = {
      {1,1},{1,5},{5,1},{3,2},{17,9},{33,19},{64,48},
      {31,32},{32,33},{63,65},{129,67}
   };
   unsigned s, bpp, r, p;
   if (argc > 1 && !strcmp(argv[1], "--bench")) { bench(); return 0; }
   if (argc > 1) { lane(3, 2, 2, 16, 1, 0, 0, 1); return failures ? 1 : 0; }
   for (s = 0; s < sizeof(sizes)/sizeof(sizes[0]); s++)
      for (bpp = 2; bpp <= 4; bpp += 2)
         for (r = 0; r < 4; r++)
            for (p = 0; p < 4; p++)
               lane(sizes[s][0], sizes[s][1], bpp, p == 3 ? sizes[s][0]*bpp : p*4, r, 0, 0, 0);
   lane(3, 5, 4, 8, 2, 1, 0, 0);
   lane(3, 5, 2, 8, 3, 0, 1, 0);
   lane(3, 5, 4, 8, 99, 0, 0, 0);
   format_override = RETRO_PIXEL_FORMAT_0RGB1555;
   lane(3, 5, 2, 16, 1, 0, 0, 0);
   format_override = RETRO_PIXEL_FORMAT_XRGB2101010;
   lane(3, 5, 4, 16, 2, 0, 0, 0);
   format_override = RETRO_PIXEL_FORMAT_HDR10_2101010;
   lane(3, 5, 4, 16, 3, 0, 0, 0);
   format_override = RETRO_PIXEL_FORMAT_UNKNOWN;
   invalid();
   callback_storage();
   if (failures) return 1;
   puts("PASS: screenshot pixels, padded strides, single allocation, lifetime and failure ownership");
   return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='screenshot-snapshot-') as tmp:
    tmp = Path(tmp)
    src = tmp / 'test.c'
    src.write_text(program)
    exe = tmp / 'test.exe'
    flags = ['-O2', '-std=gnu89', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
             '-Wno-unused-function', '-Wdeclaration-after-statement',
             '-I'+str(root), '-I'+str(root/'libretro-common/include')]
    sanitizer = os.environ.get('SANITIZER')
    if sanitizer:
        flags += ['-g', '-fsanitize='+sanitizer, '-fno-omit-frame-pointer']
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + flags + [str(src), '-o', str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get('RUNNER', '')) + [str(exe)] + sys.argv[1:], check=True)

# The screenshot task itself, with a stand-in encoder: a state's
# thumbnail dropped by content_drop_thumbnail() against the shots of
# the same slot taken after it.
start = source.index('enum screenshot_task_flags\n')
end = source.index('\n}\n', source.index('void take_screenshot_cancel(const char *path)')) + 3
internal = (root / 'tasks/tasks_internal.h').read_text()
result = internal.index('struct screenshot_result\n')
result = internal[result:internal.index('#define SCREENSHOT_IMAGE_MAX', result)]
result += '#define SCREENSHOT_IMAGE_MAX (4 * 1024 * 1024)\n'
task_program = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>
#include <retro_miscellaneous.h>
#include <retro_atomic.h>
#include <libretro.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include <streams/file_stream.h>
#include <streams/interface_stream.h>
#include <encodings/base64.h>
#include <features/features_cpu.h>
#include <queues/task_queue.h>
#include <queues/message_queue.h>
#include <gfx/scaler/scaler.h>
#include <gfx/video_frame.h>
#include <formats/rpng.h>
#include "gfx/video_defines.h"
#define HAVE_RPNG
#define MSG_FAILED_TO_TAKE_SCREENSHOT 0
''' + result + r'''
typedef struct { int unused; } nbio_budget_t;
static unsigned notices;
static void task_nbio_slice_open(nbio_budget_t *b) { (void)b; }
static void task_nbio_slice_close(nbio_budget_t *b) { (void)b; }
static bool task_nbio_slice_within_budget(void *ud, size_t avail, size_t len)
{
   return true;
}
static const char *msg_hash_to_str(int msg) { return "screenshot failed"; }
static void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   notices++;
}
char *base64(const void *data, int len, int *flen) { return NULL; }
size_t base64_inplace(uint8_t *data, size_t len, size_t capacity)
{
   return (size_t)-1;
}
retro_time_t cpu_features_get_time_usec(void)
{
   static retro_time_t now;
   return now += 1000;
}
uint64_t cpu_features_get(void) { return 0; }
static void runloop_savestate_files_changed(void) { }
/* The encoder: writes "s1", or "t1" for a scaled thumbnail, then each step
 * returns step_result, after running during_step once */
struct rpng_encoder { int unused; };
static int step_result;
static void (*during_step)(void);
rpng_encoder_t *rpng_encode_begin(const uint8_t *data,
      intfstream_t *intf_s, unsigned width, unsigned height, signed pitch,
      enum rpng_pixfmt fmt, const struct rpng_hdr_metadata *hdr)
{
   if (intfstream_write(intf_s, "s1", 2) != 2)
      return NULL;
   return (rpng_encoder_t*)calloc(1, sizeof(struct rpng_encoder));
}
rpng_encoder_t *rpng_encode_begin_thumbnail(const uint8_t *data,
      intfstream_t *intf_s, unsigned width, unsigned height, signed pitch,
      enum rpng_pixfmt fmt, unsigned out_width, unsigned out_height)
{
   if (intfstream_write(intf_s, "t1", 2) != 2)
      return NULL;
   return (rpng_encoder_t*)calloc(1, sizeof(struct rpng_encoder));
}
int rpng_encode_step(rpng_encoder_t *e,
      bool (*within)(void *userdata), void *userdata)
{
   if (during_step)
   {
      void (*f)(void) = during_step;
      during_step = NULL;
      f();
   }
   return step_result;
}
void rpng_encode_free(rpng_encoder_t *e) { free(e); }
''' + source[start:end] + r'''
#define PNG "ss_drop.state1.png"
static unsigned failures;
static retro_task_t *shot;
static screenshot_task_state_t *shot_state;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s\n", msg); failures++; } } while (0)
static bool holds(const char *path, const char *text)
{
   void *data  = NULL;
   int64_t len = 0;
   bool ok     =    filestream_read_file(path, &data, &len)
                 && len == (int64_t)strlen(text)
                 && !memcmp(data, text, (size_t)len);
   free(data);
   return ok;
}
/* A state's thumbnail on a task, as screenshot_dump() pushes one */
static void shot_start(const char *old)
{
   static const uint8_t frame[2 * 2 * 4];
   retro_task_t *task = task_init_with_state(sizeof(screenshot_task_state_t));
   screenshot_task_state_t *state = (screenshot_task_state_t*)task->state;
   memset(state, 0, sizeof(*state));
   filestream_write_file(PNG, old, strlen(old));
   state->frame             = frame;
   state->dims              = VIDEO_SCALE_PACK(2, 2);
   state->out_dims          = state->dims;
   state->pitch             = 8;
   state->pixel_format_type = RETRO_PIXEL_FORMAT_XRGB8888;
   state->flags             = SS_TASK_FLAG_SAVESTATE | SS_TASK_FLAG_SILENCE;
   state->suffix            = ".tmp";
   strlcpy(state->filename, PNG, sizeof(state->filename));
   task->handler            = task_screenshot_handler;
   task->callback           = task_screenshot_callback;
   CHECK(retro_atomic_cas_int(&screenshot_file_claim, 0, 1), "claim taken");
   state->flags            |= SS_TASK_FLAG_CLAIM;
   CHECK(task_queue_push(task), "push");
   shot       = task;
   shot_state = state;
   notices    = 0;
}
static void run(void)
{
   unsigned i;
   for (i = 0; i < 20; i++)
      task_queue_check();
   shot       = NULL;
   shot_state = NULL;
}
/* content_drop_thumbnail(): the slot's shots cancelled, its file gone */
static void drop(void)
{
   take_screenshot_cancel(PNG);
   filestream_delete(PNG);
}
/* The same from the main thread while a step runs, as the cancel
 * finder does, and the next save's shot written after it */
static void drop_during_step(void)
{
   shot_state->dropped = true;
   task_set_flags(shot, RETRO_TASK_FLG_CANCELLED, true);
   filestream_delete(PNG);
   filestream_write_file(PNG, "new", 3);
}
int main(void)
{
   task_queue_init(false, NULL);

   step_result = 0;
   shot_start("old");
   task_queue_check();
   drop();
   filestream_write_file(PNG, "new", 3);
   run();
   CHECK(holds(PNG, "new"), "a dropped thumbnail deleted the one after it");
   CHECK(!path_is_valid(PNG ".tmp"), "a dropped thumbnail left its temp");

   step_result = 1;
   during_step = drop_during_step;
   shot_start("old");
   run();
   CHECK(holds(PNG, "new"),
         "a thumbnail dropped as it finished replaced the one after it");
   CHECK(!path_is_valid(PNG ".tmp"), "a dropped thumbnail left its temp");
   CHECK(!notices, "a dropped thumbnail told of a failure");

   step_result = -1;
   shot_start("old");
   run();
   CHECK(!path_is_valid(PNG), "a failed thumbnail left an older one");

   step_result = 0;
   shot_start("old");
   task_queue_check();
   task_set_flags(shot, RETRO_TASK_FLG_CANCELLED, true);
   run();
   CHECK(!path_is_valid(PNG), "a thumbnail cancelled at exit left an older one");

   step_result = 1;
   shot_start("old");
   run();
   CHECK(holds(PNG, "s1"), "a thumbnail not written");

   shot_start("old");
   shot_state->out_dims = VIDEO_SCALE_PACK(1, 1);
   task_queue_check();
   CHECK(holds(PNG, "t1"), "a scaled thumbnail not written");
   run();

   step_result = 0;
   shot_start("old");
   shot_state->out_dims = VIDEO_SCALE_PACK(1, 1);
   task_queue_check();
   CHECK(holds(PNG, "old"), "a scaled thumbnail written in place");
   drop();
   filestream_write_file(PNG, "new", 3);
   run();
   CHECK(holds(PNG, "new"), "a dropped scaled thumbnail deleted the one after it");

   CHECK(!path_is_valid(PNG ".tmp"), "a temp left");
   filestream_delete(PNG);
   task_queue_deinit();
   if (failures)
      return 1;
   puts("PASS: a dropped state thumbnail keeps the shots after it");
   return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='screenshot-task-') as tmp:
    tmp = Path(tmp)
    src = tmp / 'task.c'
    src.write_text(task_program)
    exe = tmp / 'task.exe'
    lrc = root / 'libretro-common'
    cc = shlex.split(os.environ.get('CC', 'cc'))
    flags = ['-O1', '-std=gnu89', '-I'+str(root), '-I'+str(lrc/'include')]
    sanitizer = os.environ.get('SANITIZER')
    if sanitizer:
        flags += ['-g', '-fsanitize='+sanitizer, '-fno-omit-frame-pointer']
    subprocess.run(cc + flags + ['-Wall', '-Wextra', '-Werror',
                   '-Wno-unused-parameter', '-Wno-unused-function',
                   '-Wdeclaration-after-statement', '-c', str(src),
                   '-o', str(tmp/'task.o')], check=True)
    libs = ['queues/task_queue.c', 'streams/file_stream.c',
            'streams/interface_stream.c', 'streams/memory_stream.c',
            'vfs/vfs_implementation.c', 'file/file_path.c',
            'file/file_path_io.c', 'compat/compat_strl.c',
            'compat/compat_posix_string.c', 'compat/fopen_utf8.c',
            'encodings/encoding_utf.c', 'string/stdstring.c',
            'time/rtime.c', 'string/rstrtod.c',
            'encodings/encoding_crc32.c', 'gfx/scaler/scaler.c',
            'gfx/scaler/scaler_int.c', 'gfx/scaler/pixconv.c',
            'gfx/scaler/scaler_filter.c']
    subprocess.run(cc + flags + [str(tmp/'task.o')]
                   + [str(lrc/f) for f in libs] + ['-lm', '-o', str(exe)],
                   check=True)
    subprocess.run(shlex.split(os.environ.get('RUNNER', '')) + [str(exe)],
                   check=True, cwd=str(tmp))
