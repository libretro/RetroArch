/* Menu-owned QR session. Only an explicit copy publishes a payload. */
#include <stdlib.h>
#include <string.h>
#include <retro_atomic.h>
#include <retro_endianness.h>
#include <formats/rqr.h>
#ifdef ANDROID
#include <encodings/utf.h>
#endif
#include <formats/image.h>
#include <features/features_cpu.h>
#include <libretro.h>
#include "../camera/camera_driver.h"
#include "../frontend/clipboard.h"
#include "../gfx/gfx_display.h"
#include "../runloop.h"
#include "menu_qr.h"
#ifdef MENU_QR_PACKED_PNG
#include <encodings/crc32.h>
#include <encodings/deflate.h>
#define QR_PNG_LIMIT 640
#define QR_PNG_BYTES (68 + (QR_PNG_LIMIT/8 + 1)*QR_PNG_LIMIT)
#endif

enum qr_mode { QR_STANDALONE, QR_SHARE, QR_IMPORT };
enum qr_action { QR_TOGGLE = 1, QR_PASTE, QR_CAMERA, QR_COPY, QR_IMAGE };

/* The input thread posts commands. Preview, paste and drop producers
 * never wait for the renderer, and the renderer never waits for them. */
static retro_atomic_int_t qr_enabled, qr_active, qr_pending, qr_busy;
static retro_atomic_int_t qr_keys[3];
#ifdef MENU_QR_DRAG
static unsigned qr_serial;
#endif
static struct
{
   rqr_grid_t grid;
   /* Encoding and text export are mutually exclusive under qr_busy.
    * Both need the original payload, so keep it outside this union. */
   union
   {
      rqr_grid_t scratch;
#ifdef ANDROID
      uint16_t wide[2953];
#endif
   } work;
   rqr_result_t result;
   enum qr_mode mode;
   bool ready, decoded; /* display grid and decoded payload, respectively */
#ifdef MENU_QR_DRAG
   unsigned ticket, dims, side;
#endif
   retro_time_t until, next;
} session;

#if defined(MENU_QR_SELECTION) && defined(HAVE_CLIPBOARD_PNG_WRITE) && !defined(MENU_QR_COCOA)
#define QR_PNG_SPARE
static retro_atomic_ptr_t qr_png_spare;
#endif

static void qr_message(const char *msg)
{
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

bool menu_qr_active(void)
{
   return retro_atomic_load_acquire_int(&qr_active) != 0;
}

/* Camera dispatch lends frames to menu_qr_preview before calling the
 * sink. Request both CPU formats without staging a display texture. */
static void qr_sink_raw(void *user, const uint32_t *pixels,
      unsigned width, unsigned height, size_t pitch)
{
   (void)user;
   (void)pixels;
   (void)width;
   (void)height;
   (void)pitch;
}

static void qr_sink_planar(void *user, const struct retro_camera_planar_frame *frame)
{
   (void)user;
   (void)frame;
}

static bool qr_camera_owned;

static void qr_camera_stop(void)
{
   if (qr_camera_owned && camera_state_get_ptr()->preview.raw == qr_sink_raw)
      camera_driver_preview_close();
   qr_camera_owned = false;
}

void menu_qr_enable(bool enabled)
{
   unsigned i;
   retro_atomic_store_release_int(&qr_enabled, enabled);
   if (enabled)
      return;
   qr_camera_stop();
#ifdef QR_PNG_SPARE
   free(retro_atomic_exchange_ptr(&qr_png_spare, NULL));
#endif
   retro_atomic_store_release_int(&qr_active, 0);
   retro_atomic_store_release_int(&qr_pending, 0);
   if (retro_atomic_cas_int(&qr_busy, 0, 1))
   {
      memset(&session, 0, sizeof(session));
      retro_atomic_store_release_int(&qr_busy, 0);
   }
   for (i = 0; i < 3; i++)
      retro_atomic_store_release_int(&qr_keys[i], 0);
}

bool menu_qr_key(bool down, unsigned code, bool command, bool shift)
{
   int key = code == RETROK_k ? 0 : code == RETROK_v ? 1 :
         code == RETROK_c ? 2 : -1;
   int action;
   if (key < 0 || !retro_atomic_load_acquire_int(&qr_enabled))
      return false;
   if (!down)
      return retro_atomic_exchange_int(&qr_keys[key], 0) != 0;
   if (!command || (!key ? !shift : !menu_qr_active()))
      return false;
   action = !key ? QR_TOGGLE : key == 1 ? (shift ? QR_CAMERA : QR_PASTE)
         : (shift ? QR_IMAGE : QR_COPY);
   if (!retro_atomic_exchange_int(&qr_keys[key], 1))
      retro_atomic_cas_int(&qr_pending, 0, action);
   return true;
}

void menu_qr_close(void)
{
   retro_atomic_store_release_int(&qr_active, 0);
   retro_atomic_store_release_int(&qr_pending, 0);
}

bool menu_qr_open(size_t (*write_text)(char *, size_t, void *), void *ctx)
{
   bool ok = true;
   if (!retro_atomic_load_acquire_int(&qr_enabled) || menu_qr_active()
         || !retro_atomic_cas_int(&qr_busy, 0, 1))
      return false;
   session.ready = session.decoded = false;
   session.until = 0;
   session.mode = write_text ? QR_SHARE : QR_IMPORT;
#ifdef MENU_QR_DRAG
   session.ticket = 0;
#endif
   if (write_text)
   {
      rqr_result_t *result = &session.result;
      result->length = write_text((char*)result->bytes, 2954, ctx);
      ok = result->length && result->length <= 2953
            && rqr_encode(&session.grid, &session.work.scratch,
                  result->bytes, result->length, RQR_LOW);
      session.ready = session.decoded = ok;
   }
   if (ok)
      retro_atomic_store_release_int(&qr_active, 1);
   retro_atomic_store_release_int(&qr_busy, 0);
   return ok;
}

void menu_qr_request_paste(bool camera)
{
   if (menu_qr_active())
      retro_atomic_cas_int(&qr_pending, 0, camera ? QR_CAMERA : QR_PASTE);
}

/* Let an address prompt take over as soon as the camera is unavailable
 * or times out. A result awaiting consumption still owns the session. */
bool menu_qr_scan_pending(void)
{
   bool pending;
   int request;
   if (!retro_atomic_cas_int(&qr_busy, 0, 1))
      return true;
   request = retro_atomic_load_acquire_int(&qr_pending);
   pending = session.until || session.decoded || request == QR_CAMERA || request == QR_PASTE;
   retro_atomic_store_release_int(&qr_busy, 0);
   return pending;
}

void menu_qr_request_copy_image(void)
{
   if (menu_qr_active())
      retro_atomic_cas_int(&qr_pending, 0, QR_IMAGE);
}

/* An import consumes the scanner/clipboard result directly. Only the
 * display paths need to construct a grid from those bytes. */
static bool qr_accept_result(void)
{
   rqr_result_t *result = &session.result;
   session.decoded = result->length != 0;
   return session.decoded && (session.mode == QR_IMPORT ||
         rqr_encode(&session.grid, &session.work.scratch,
            result->bytes, result->length, RQR_LOW));
}

static bool qr_accept_text(const char *text, size_t length, void *ctx)
{
   (void)ctx;
   if (session.mode == QR_IMPORT)
   {
      /* A borrowed text drop may expire before the next canvas tick. */
      if (!text || !length || length > 2953)
         return false;
      memcpy(session.result.bytes, text, length);
      session.result.length = length;
      return qr_accept_result();
   }
   session.decoded = false;
   return length && rqr_encode(&session.grid, &session.work.scratch,
         (const uint8_t*)text, length, RQR_LOW);
}

static bool qr_scan_view(const rqr_image_t *image)
{
   return rqr_scan(image, &session.result) && qr_accept_result();
}

static bool qr_scan_pixels(const void *pixels, unsigned width, unsigned height,
      size_t pitch, bool planar)
{
   rqr_image_t image;
   if (!pixels || !width || !height || !pitch || height > SIZE_MAX / pitch)
      return false;
   image.pixels = (const uint8_t*)pixels;
   image.width  = width;
   image.height = height;
   image.pitch  = pitch;
   image.size   = pitch * height;
#ifdef MSB_FIRST
   image.format = planar ? RQR_Y8 : RQR_ARGB32;
#else
   image.format = planar ? RQR_Y8 : RQR_BGRA32;
#endif
   return qr_scan_view(&image);
}

static void qr_received(bool ok)
{
#ifdef MENU_QR_DRAG
   session.ticket = 0;
#endif
   session.ready = ok && session.mode != QR_IMPORT;
   if (session.mode == QR_IMPORT)
      session.decoded = ok;
   session.until = 0;
   if (ok && session.mode != QR_STANDALONE)
      return;
   qr_message(ok ? "QR ready. Copy text or Shift+Copy for image."
         : "QR input failed or payload too large.");
}

bool menu_qr_begin_drop(void)
{
   return retro_atomic_cas_int(&qr_busy, 0, 1);
}

void menu_qr_text(const char *text, size_t length)
{
   qr_received(qr_accept_text(text, length, NULL));
   retro_atomic_store_release_int(&qr_busy, 0);
}

#ifdef ANDROID
bool menu_qr_scan_drop(const struct rqr_image *image)
{
   return qr_scan_view(image);
}

void menu_qr_finish_drop(bool ok)
{
   qr_received(ok);
   retro_atomic_store_release_int(&qr_busy, 0);
}
#endif

void menu_qr_image(const void *pixels, unsigned width, unsigned height)
{
   qr_received(qr_scan_pixels(pixels, width, height, (size_t)width*4, false));
   retro_atomic_store_release_int(&qr_busy, 0);
}

void menu_qr_preview(const void *pixels, unsigned width, unsigned height,
      size_t pitch, bool planar)
{
   if (!menu_qr_active() || !retro_atomic_cas_int(&qr_busy, 0, 1))
      return;
   if (session.until)
   {
      retro_time_t now = cpu_features_get_time_usec();
      if (now < session.until && now >= session.next)
      {
         session.next = now + 200000;
         if (qr_scan_pixels(pixels, width, height, pitch, planar))
            qr_received(true);
      }
   }
   retro_atomic_store_release_int(&qr_busy, 0);
}

#if defined(_WIN32) && defined(HAVE_CLIPBOARD_IMAGE_WRITE)
static void qr_visit(const void *pixels, unsigned width, unsigned height, void *ctx)
{
   *(bool*)ctx = qr_scan_pixels(pixels, width, height, (size_t)width*4, false);
}
#endif

#ifdef HAVE_CLIPBOARD_PNG_VISIT
static bool qr_scan_png(const void *data, size_t size);
#endif

static bool qr_paste(void)
{
#ifdef ANDROID
   bool scanned;
   rqr_result_t *result = &session.result;
   if (frontend_clipboard_visit_qr(qr_scan_png, qr_scan_view, &scanned))
      return scanned;
   /* Android may coerce an image URI to text. Try the image first. */
   result->length = frontend_clipboard_read_utf8_into(result->bytes,
         sizeof(result->bytes));
   return qr_accept_result();
#else
   struct clipboard_image image = {0};
   bool ok;
#if defined(_WIN32) && defined(HAVE_CLIPBOARD_IMAGE_WRITE)
   rqr_result_t *result = &session.result;
   result->length = frontend_clipboard_read_utf8_into(result->bytes,
         sizeof(result->bytes));
   if (result->length)
      return qr_accept_result();
   if (frontend_clipboard_visit_bgrx(qr_visit, &ok))
      return ok;
#else
   if (frontend_clipboard_read_text(qr_accept_text, NULL))
      return true;
#endif
#ifdef HAVE_CLIPBOARD_PNG_VISIT
   if (!frontend_clipboard_get_image_or_visit_png(&image, qr_scan_png))
      return false;
   if (!image.pixels)
      return true;
#else
   if (!frontend_clipboard_get_image(&image))
      return false;
#endif
   ok = qr_scan_pixels(image.pixels, image.width, image.height,
         (size_t)image.width*4, false);
   free(image.pixels);
   return ok;
#endif
}

#if defined(_WIN32) && defined(HAVE_CLIPBOARD_IMAGE_WRITE)
struct qr_canvas
{
   uint32_t *pixels;
   unsigned side;
};

static void qr_fill(void *ctx, unsigned x, unsigned y, unsigned w,
      unsigned h, bool dark)
{
   struct qr_canvas *c = (struct qr_canvas*)ctx;
   unsigned i;
   for (; h; h--, y++)
   {
      uint32_t *row = c->pixels + y*c->side + x;
      for (i = 0; i < w; i++)
         row[i] = dark ? 0xff000000u : 0xffffffffu;
   }
}

static void qr_paint(uint32_t *pixels, unsigned side)
{
   struct qr_canvas canvas;
   canvas.pixels = pixels;
   canvas.side = side;
   rqr_draw(&session.grid, side, qr_fill, &canvas);
}

static unsigned qr_export_side(void)
{
   unsigned modules = session.grid.bytes[0]+8;
   return modules * (768/modules);
}

static bool qr_copy_image(void)
{
   return frontend_clipboard_draw_square(qr_export_side(), qr_paint);
}
#elif defined(MENU_QR_SELECTION) && defined(HAVE_CLIPBOARD_PNG_WRITE) && !defined(MENU_QR_COCOA)
/* Selection owners retain immutable bytes across QR replacement. Keep
 * one released allocation, even if a Wayland writer returns it late. */
static void qr_png_release(void *png)
{
   if (!retro_atomic_load_acquire_int(&qr_enabled) ||
         !retro_atomic_cas_ptr(&qr_png_spare, NULL, png))
      free(png);
   else if (!retro_atomic_load_acquire_int(&qr_enabled))
      free(retro_atomic_exchange_ptr(&qr_png_spare, NULL));
}

static bool qr_copy_image(void)
{
   unsigned size;
   uint8_t *png = (uint8_t*)retro_atomic_exchange_ptr(&qr_png_spare, NULL);
   if (!png)
      png = (uint8_t*)malloc(QR_PNG_BYTES);
   if (!png)
      return false;
   size = menu_qr_png_write(png, QR_PNG_BYTES, &session.grid);
   if (!size)
   {
      qr_png_release(png);
      return false;
   }
   return frontend_clipboard_offer_png_ref(png, size, qr_png_release);
}
#endif

/* Clipboard text must survive conversion to a native Unicode string.
 * Keep arbitrary binary data available through image copy only. */
static bool qr_is_text(const uint8_t *p, size_t len)
{
   const uint8_t *end = p + len;
   while (p < end)
   {
      unsigned lead = *p++;
      int need;
      if (!lead)
         return false;
      if (lead < 128)
         continue;
      if (lead < 0xc2 || lead > 0xf4)
         return false;
      need = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
      if (end-p < need || (lead == 0xe0 && *p < 0xa0) ||
            (lead == 0xed && *p >= 0xa0) || (lead == 0xf0 && *p < 0x90) ||
            (lead == 0xf4 && *p >= 0x90))
         return false;
      while (need--)
         if ((*p++ & 0xc0) != 0x80)
            return false;
   }
   return len != 0;
}

static bool qr_prepare_text(void)
{
   rqr_result_t *result = &session.result;
   if (!session.decoded)
      session.decoded = rqr_decode(&session.grid, result);
   return session.decoded && qr_is_text(result->bytes, result->length);
}

bool menu_qr_consume(void (*receive)(char *, void *), void *ctx)
{
   bool ready;
   if (!menu_qr_active() || !retro_atomic_cas_int(&qr_busy, 0, 1))
      return false;
   ready = session.mode == QR_IMPORT && session.decoded;
   if (ready)
   {
      rqr_result_t *result = &session.result;
      bool valid = result->length <= 2953
            && qr_is_text(result->bytes, result->length);
      session.ready = session.decoded = false;
      if (valid)
         result->bytes[result->length] = 0;
      receive(valid ? (char*)result->bytes : NULL, ctx);
   }
   retro_atomic_store_release_int(&qr_busy, 0);
   return ready;
}

#ifdef ANDROID
/* qr_prepare_text has validated the complete UTF-8 payload. One UTF-16
 * unit per input byte is sufficient even for supplementary characters. */
static size_t qr_android_text(void)
{
   size_t capacity = sizeof(session.work.wide) / sizeof(session.work.wide[0]);
   if (session.result.length > capacity)
      return 0;
   return utf8_conv_utf16(session.work.wide, capacity,
         (const char*)session.result.bytes, session.result.length);
}
#endif

#if defined(MENU_QR_SELECTION) && !defined(MENU_QR_COCOA) && !defined(_WIN32) && !defined(ANDROID)
/* X11 and Wayland retain the offered text after the QR session ends.
 * Prepare the next selection before its predecessor is released. */
#define QR_TEXT_SELECTION
struct qr_text_selection
{
   char bytes[2954];
   size_t length;
};

static void qr_text_release(void *owner)
{
   struct qr_text_selection *slot = (struct qr_text_selection*)owner;
   memset(slot->bytes, 0, slot->length);
   slot->length = 0;
}

static bool qr_offer_text(const rqr_result_t *result)
{
   static struct qr_text_selection slots[2];
   unsigned i;
   for (i = 0; i < sizeof(slots) / sizeof(slots[0]); i++)
   {
      struct qr_text_selection *slot = &slots[i];
      if (slot->length || result->length >= sizeof(slot->bytes))
         continue;
      memcpy(slot->bytes, result->bytes, result->length + 1);
      slot->length = result->length;
      if (frontend_clipboard_offer_text(slot->bytes, slot, qr_text_release))
         return true;
      qr_text_release(slot);
      return false;
   }
   return frontend_clipboard_set_text((const char*)result->bytes);
}
#endif

static bool qr_copy_text(void)
{
   if (!qr_prepare_text())
      return false;
#ifdef ANDROID
   return frontend_clipboard_copy_qr_text(session.work.wide, qr_android_text());
#elif defined(QR_TEXT_SELECTION)
   return qr_offer_text(&session.result);
#else
   return frontend_clipboard_set_text((const char*)session.result.bytes);
#endif
}

void menu_qr_poll(void)
{
   int action;
   bool scan;
   if (!menu_qr_active() && !retro_atomic_load_acquire_int(&qr_pending))
   {
      qr_camera_stop();
      return;
   }
   if (!retro_atomic_cas_int(&qr_busy, 0, 1))
      return;
   action = retro_atomic_exchange_int(&qr_pending, 0);
   if (action == QR_TOGGLE)
   {
      int active = !menu_qr_active();
      memset(&session, 0, sizeof(session));
      retro_atomic_store_release_int(&qr_active, active);
      qr_message(active ? "QR mode. Paste, drop, or Shift+Paste for camera preview."
            : "QR mode off.");
   }
   else if (menu_qr_active())
   {
      if (action == QR_PASTE)
         qr_received(qr_paste());
      else if (action == QR_CAMERA)
      {
         session.ready = session.decoded = false;
         session.next  = 0;
         session.until = cpu_features_get_time_usec() + 10000000;
         qr_message("Scanning for a QR code for 10 seconds.");
      }
      else if (action == QR_COPY || action == QR_IMAGE)
      {
         bool ok = false;
         if (session.ready && action == QR_COPY)
            ok = qr_copy_text();
#ifdef MENU_QR_COCOA
         if (session.ready && action == QR_IMAGE)
            ok = cocoa_qr_copy_image(&session.grid);
#elif defined(ANDROID)
         if (session.ready && action == QR_IMAGE)
            ok = frontend_clipboard_copy_qr(&session.grid);
#elif defined(HAVE_CLIPBOARD_IMAGE_WRITE)
         if (session.ready && action == QR_IMAGE)
            ok = qr_copy_image();
#endif
         qr_message(ok ? "QR copied." : "QR copy unavailable.");
      }
      else if (session.until && cpu_features_get_time_usec() >= session.until)
      {
         session.until = 0;
         qr_message("No QR found in camera preview.");
      }
   }
   scan = menu_qr_active() && session.mode == QR_IMPORT && session.until;
   retro_atomic_store_release_int(&qr_busy, 0);

   /* Poll outside qr_busy so the synchronous frame callback can scan.
    * An existing preview already has a poll owner. */
   if (!scan)
      qr_camera_stop();
   else
   {
      camera_driver_state_t *camera = camera_state_get_ptr();
      if (!camera->preview_on)
      {
         static const camera_preview_sink_t sink = {
            qr_sink_planar, qr_sink_raw, NULL
         };
         camera_driver_preview_open(&sink);
         qr_camera_owned = true;
      }
      if (camera->preview.raw == qr_sink_raw)
      {
         enum camera_preview_state state = camera_driver_preview_poll();
         if (state != CAMERA_PREVIEW_SHARED && state != CAMERA_PREVIEW_OWN)
         {
            if (retro_atomic_cas_int(&qr_busy, 0, 1))
            {
               session.until = 0;
               retro_atomic_store_release_int(&qr_busy, 0);
               qr_camera_stop();
               qr_message(state == CAMERA_PREVIEW_DISALLOWED
                     ? "Camera access is disabled." : "Camera unavailable.");
            }
         }
      }
   }
}

void menu_qr_draw(struct video_frame_info *info)
{
   if (!menu_qr_active() || !retro_atomic_cas_int(&qr_busy, 0, 1))
      return;
   if (session.ready)
   {
      video_driver_state_t *video = video_state_get_ptr();
      gfx_display_t *disp = disp_get_ptr();
      unsigned w = VIDEO_SCALE_W(info->dims), h = VIDEO_SCALE_H(info->dims);
      unsigned n = session.grid.bytes[0]+8;
      unsigned available = session.mode == QR_SHARE ? h * 2 / 3 : h;
      unsigned side = ((w < available ? w : available)/n)*n;
      if (video->current_video && video->current_video->set_viewport)
         video->current_video->set_viewport(video->data, info->dims, true, false);
      side = gfx_display_draw_qr(disp, info->userdata, info->dims,
            (w-side)/2, (h-side)/2, side, &session.grid);
      gfx_display_flush_batch(disp);
#ifdef MENU_QR_DRAG
      if (!session.ticket || session.dims != info->dims || session.side != side)
      {
         if (!++qr_serial)
            ++qr_serial;
         session.ticket = qr_serial;
         session.dims = info->dims;
         session.side = side;
      }
#endif
      if (video->current_video && video->current_video->set_viewport)
         video->current_video->set_viewport(video->data, info->dims, false, true);
   }
   retro_atomic_store_release_int(&qr_busy, 0);
}

#ifdef MENU_QR_DRAG
unsigned menu_qr_drag_hit(int x, int y, unsigned width, unsigned height)
{
   unsigned ticket = 0;
   if (x < 0 || y < 0 || (unsigned)x >= width || (unsigned)y >= height ||
         !menu_qr_active() || !retro_atomic_cas_int(&qr_busy, 0, 1))
      return 0;
   if (session.ready && session.ticket && session.side)
   {
      unsigned w = VIDEO_SCALE_W(session.dims);
      unsigned h = VIDEO_SCALE_H(session.dims);
      unsigned px = (unsigned)(((uint64_t)x*w)/width);
      unsigned py = (unsigned)(((uint64_t)y*h)/height);
      if (px - (w-session.side)/2 < session.side &&
            py - (h-session.side)/2 < session.side)
         ticket = session.ticket;
   }
   retro_atomic_store_release_int(&qr_busy, 0);
   return ticket;
}

void *menu_qr_drag_export(unsigned ticket, bool text,
      void *(*consume)(const menu_qr_export_t *view))
{
   void *result = NULL;
   if (!ticket || !consume || !menu_qr_active() ||
         !retro_atomic_cas_int(&qr_busy, 0, 1))
      return NULL;
   if (session.ready && session.ticket == ticket && (!text || qr_prepare_text()))
   {
      menu_qr_export_t view = {0};
      if (text)
      {
         view.text = (const char*)session.result.bytes;
         view.length = session.result.length;
#ifdef ANDROID
         view.wide = session.work.wide;
         view.units = qr_android_text();
#endif
      }
      else
      {
         view.grid = &session.grid;
#if defined(_WIN32) && defined(HAVE_CLIPBOARD_IMAGE_WRITE)
         view.side = qr_export_side();
         view.paint = qr_paint;
#endif
      }
      result = consume(&view);
   }
   retro_atomic_store_release_int(&qr_busy, 0);
   return result;
}
#endif

#ifdef MENU_QR_PACKED_PNG
/* A one-bit square at most 640 pixels across fits in a single stored
 * DEFLATE block, including one filter byte per scanline. Write the runs
 * into IDAT itself, with no second image or compression workspace. */

struct qr_png_rows
{
   uint8_t *pixels;
   unsigned pitch;
};

static void qr_png_rect(void *ctx, unsigned x, unsigned y, unsigned w,
      unsigned h, bool dark)
{
   struct qr_png_rows *rows = (struct qr_png_rows*)ctx;
   unsigned i;
   for (; h; h--, y++)
   {
      uint8_t *row = rows->pixels + y*rows->pitch;
      if (!dark)
      {
         row[0] = 0;
         memset(row+1, 255, rows->pitch-1);
      }
      else
         for (i = x; i < x+w; i++)
            row[1+i/8] &= (uint8_t)~(128u >> (i%8));
   }
}

static void qr_png_u32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24);
   p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >> 8);
   p[3] = (uint8_t)v;
}

static void qr_png_header(uint8_t *buf, unsigned side, unsigned len)
{
   memcpy(buf, "\211PNG\r\n\032\n\0\0\0\015IHDR", 16);
   qr_png_u32(buf+16, side);
   qr_png_u32(buf+20, side);
   memcpy(buf+24, "\1\0\0\0\0", 5);
   qr_png_u32(buf+29, encoding_crc32(0, buf+12, 17));
   qr_png_u32(buf+33, len+11);
   memcpy(buf+37, "IDAT\170\1\1", 7);
   buf[44] = (uint8_t)len;
   buf[45] = (uint8_t)(len >> 8);
   buf[46] = (uint8_t)~buf[44];
   buf[47] = (uint8_t)~buf[45];
}

static void qr_png_footer(uint8_t *end, const uint8_t *buf, unsigned len)
{
   qr_png_u32(end, encoding_adler32(1, buf+48, len));
   qr_png_u32(end+4, encoding_crc32(0, buf+37, len+15));
   memcpy(end+8, "\0\0\0\0IEND\256\102\140\202", 12);
}

/* Only accept our single stored block, with no row filters. Rebuild
 * the fixed fields and checksums so the reader tracks the writer. */
static bool qr_scan_png(const void *data, size_t size)
{
   const uint8_t *buf = (const uint8_t*)data;
   uint8_t header[48], footer[20];
   unsigned side, pitch, len, y;
   rqr_image_t image;
   if (!buf || size < 68 || size > QR_PNG_BYTES)
      return false;
   side = ((unsigned)buf[18] << 8) | buf[19];
   if (side < 21 || side > QR_PNG_LIMIT)
      return false;
   pitch = 1 + (side+7)/8;
   len = pitch * side;
   if (size != len+68)
      return false;
   qr_png_header(header, side, len);
   if (memcmp(header, buf, sizeof(header)))
      return false;
   qr_png_footer(footer, buf, len);
   if (memcmp(footer, buf+48+len, sizeof(footer)))
      return false;
   for (y = 0; y < side; y++)
      if (buf[48+y*pitch])
         return false;
   image.pixels = buf+49;
   image.width = image.height = side;
   image.size = len-1;
   image.pitch = pitch;
   image.format = RQR_MONO1;
   return qr_scan_view(&image);
}

bool menu_qr_try_png_drop(const void *data, size_t size)
{
   if (!qr_scan_png(data, size))
      return false;
   qr_received(true);
   retro_atomic_store_release_int(&qr_busy, 0);
   return true;
}

unsigned menu_qr_png_write(uint8_t *buf, size_t capacity, const rqr_grid_t *grid)
{
   struct qr_png_rows rows;
   unsigned n, side, len;
   if (!grid || !grid->bytes[0])
      return 0;
   n = grid->bytes[0]+8;
   side = QR_PNG_LIMIT/n*n;
   rows.pitch = 1+(side+7)/8;
   len = rows.pitch*side;
   if (!buf)
      return len+68;
   if (capacity < len+68)
      return 0;
   rows.pixels = buf+48;
   if (rqr_draw(grid, side, qr_png_rect, &rows) != side)
      return 0;
   qr_png_header(buf, side, len);
   qr_png_footer(buf+48+len, buf, len);
   return len+68;
}
#endif

#ifdef MENU_QR_SELECTION
static retro_atomic_int_t qr_transfer_busy;
static menu_qr_transfer_t qr_transfer;
static uint8_t qr_transfer_bytes[QR_PNG_BYTES];

static void *qr_pack_transfer(const menu_qr_export_t *view)
{
   if (view->text)
   {
      if (view->length > sizeof(qr_transfer_bytes))
         return NULL;
      memcpy(qr_transfer_bytes, view->text, view->length);
      qr_transfer.length = (unsigned)view->length;
   }
   else
      qr_transfer.length = menu_qr_png_write(qr_transfer_bytes,
            sizeof(qr_transfer_bytes), view->grid);
   qr_transfer.bytes = qr_transfer_bytes;
   return qr_transfer.length ? &qr_transfer : NULL;
}

const menu_qr_transfer_t *menu_qr_drag_acquire(unsigned ticket, bool text)
{
   if (!retro_atomic_cas_int(&qr_transfer_busy, 0, 1))
      return NULL;
   if (menu_qr_drag_export(ticket, text, qr_pack_transfer))
      return &qr_transfer;
   retro_atomic_store_release_int(&qr_transfer_busy, 0);
   return NULL;
}

void menu_qr_drag_release(const menu_qr_transfer_t *transfer)
{
   if (transfer == &qr_transfer)
   {
      memset(qr_transfer_bytes, 0, transfer->length);
      retro_atomic_store_release_int(&qr_transfer_busy, 0);
   }
}
#endif
