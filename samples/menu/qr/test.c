/* Windows menu smoke test. Never touches the system clipboard or camera. */
#include <windows.h>
#include <assert.h>
#include <string.h>
#include "../../../menu/menu_qr.c"
#include "camera_stub.h"
#include "drag_stub.h"
#include "../../../gfx/common/win32_qr_drag.h"

static uint32_t dib[768*768];
static uint8_t y_plane[768*768];
static unsigned side, copies, draws;
static retro_time_t now;
static const char *text;
static char copied[64];

retro_time_t cpu_features_get_time_usec(void)
{
   return now;
}

void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   assert(msg && strlen(msg) == len);
   (void)prio;
   (void)duration;
   (void)flush;
   (void)title;
   (void)icon;
   (void)category;
}

gfx_display_t *disp_get_ptr(void)
{
   return NULL;
}

video_driver_state_t *video_state_get_ptr(void)
{
   static video_driver_state_t video;
   return &video;
}

void gfx_display_flush_batch(gfx_display_t *disp)
{
   (void)disp;
}

unsigned gfx_display_draw_qr(gfx_display_t *display, void *userdata,
      unsigned dims, int x, int y, unsigned limit, const struct rqr_grid *grid)
{
   assert(grid && limit && x >= 0 && y >= 0);
   draws++;
   (void)display;
   (void)userdata;
   (void)dims;
   return limit;
}

size_t frontend_clipboard_read_utf8_into(uint8_t *dst, size_t capacity)
{
   size_t len = text ? strlen(text) : 0;
   if (!len || len >= capacity)
      return 0;
   memcpy(dst, text, len+1);
   return len;
}

bool frontend_clipboard_set_text(const char *s)
{
   assert(strlen(s) < sizeof(copied));
   memcpy(copied, s, strlen(s)+1);
   copies++;
   return true;
}

bool frontend_clipboard_draw_square(unsigned width,
      void (*paint)(uint32_t*, unsigned))
{
   assert(width <= 768);
   side = width;
   paint(dib, width);
   return true;
}

#ifdef HAVE_CLIPBOARD_PNG_VISIT
static uint8_t test_png[QR_PNG_BYTES];
static unsigned png_size;

uint64_t cpu_features_get(void)
{
   return 0;
}

bool frontend_clipboard_get_image_or_visit_png(struct clipboard_image *image,
      bool (*visit)(const void *, size_t))
{
   image->pixels = NULL;
   return png_size && visit(test_png, png_size);
}
#endif

bool frontend_clipboard_visit_bgrx(void (*visit)(const void*, unsigned,
      unsigned, void*), void *ctx)
{
#ifdef HAVE_CLIPBOARD_PNG_VISIT
   if (png_size)
      return false;
#endif
   visit(dib, side, side, ctx);
   return true;
}

bool frontend_clipboard_get_image(struct clipboard_image *image)
{
   (void)image;
   assert(0);
   return false;
}

static void key(unsigned code, bool shift)
{
   assert(menu_qr_key(true, code, true, shift));
   assert(menu_qr_key(true, code, true, shift));
   menu_qr_poll();
   assert(menu_qr_key(false, code, false, false));
}

static void test_drag(video_frame_info_t *info, const char *payload)
{
   FORMATETC fmt = {CF_DIB, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
   STGMEDIUM medium = {0};
   const BITMAPINFOHEADER *dib_header;
   const wchar_t *wide;
   IDataObject *picture, *string;
   HMODULE shell;
   unsigned ticket = menu_qr_drag_hit(400, 300, 800, 600);
   rqr_image_t image;
   static rqr_result_t result;
   assert(ticket && !menu_qr_drag_hit(0, 0, 800, 600));
   assert(menu_qr_drag_hit(800, 600, 1600, 1200) == ticket);
   assert(!menu_qr_drag_hit(-1, 0, 800, 600));
   assert(!menu_qr_drag_hit(0, 0, 0, 0));
   assert(qr_source_continue(&qr_drag_source, TRUE, MK_LBUTTON) == DRAGDROP_S_CANCEL);
   assert(qr_source_continue(&qr_drag_source, FALSE, MK_LBUTTON) == S_OK);
   assert(qr_source_continue(&qr_drag_source, FALSE, 0) == DRAGDROP_S_DROP);
   menu_qr_draw(info);
   assert(menu_qr_drag_hit(400, 300, 800, 600) == ticket);
   /* The standalone harness lacks the window driver shell imports. */
   shell = LoadLibraryA("shell32.dll");
   assert(shell);
   {
      uint8_t bytes[] = "core";
      menu_qr_transfer_t view = {bytes, sizeof(bytes) - 1};
      IDataObject *out = win32_drag_object(0, true, &view);
      IDataObject *png = win32_drag_object(0, false, &view);
      assert(out && png);
      bytes[0] = 0; /* The native object must own its snapshot. */
      fmt.cfFormat = CF_UNICODETEXT;
      assert(SUCCEEDED(out->lpVtbl->GetData(out, &fmt, &medium)));
      wide = (const wchar_t*)GlobalLock(medium.hGlobal);
      assert(wide && !wcscmp(wide, L"core"));
      GlobalUnlock(medium.hGlobal);
      ReleaseStgMedium(&medium);
      fmt.cfFormat = RegisterClipboardFormatA("PNG");
      assert(SUCCEEDED(png->lpVtbl->GetData(png, &fmt, &medium)));
      assert(!memcmp(GlobalLock(medium.hGlobal), "core", 4));
      GlobalUnlock(medium.hGlobal);
      ReleaseStgMedium(&medium);
      fmt.cfFormat = CF_DIB;
      out->lpVtbl->Release(out);
      png->lpVtbl->Release(png);
   }
   picture = win32_qr_object(ticket, false);
   string = win32_qr_object(ticket, true);
   assert(picture && string);
   assert(picture->lpVtbl->QueryGetData(picture, &fmt) == S_OK);
   assert(string->lpVtbl->QueryGetData(string, &fmt) != S_OK);
   fmt.cfFormat = CF_UNICODETEXT;
   assert(string->lpVtbl->QueryGetData(string, &fmt) == S_OK);
   assert(picture->lpVtbl->QueryGetData(picture, &fmt) != S_OK);
   fmt.cfFormat = CF_DIB;
   /* Replace the symbol before the target retrieves either medium. */
   assert(menu_qr_begin_drop());
   menu_qr_text("a\0b", 3);
   menu_qr_draw(info);
   assert(!win32_qr_object(ticket, false));
   ticket = menu_qr_drag_hit(400, 300, 800, 600);
   assert(ticket && !win32_qr_object(ticket, true));
   info->dims = VIDEO_SCALE_PACK(640, 480);
   menu_qr_draw(info);
   assert(!win32_qr_object(ticket, false));
   assert(SUCCEEDED(picture->lpVtbl->GetData(picture, &fmt, &medium)));
   picture->lpVtbl->Release(picture);
   dib_header = (const BITMAPINFOHEADER*)GlobalLock(medium.hGlobal);
   assert(dib_header && dib_header->biHeight < 0 && dib_header->biBitCount == 32);
   image.pixels = (const uint8_t*)(dib_header+1);
   image.width = dib_header->biWidth;
   image.height = -dib_header->biHeight;
   image.pitch = image.width*4;
   image.format = RQR_BGRA32;
   image.size = GlobalSize(medium.hGlobal)-sizeof(*dib_header);
   assert(rqr_scan(&image, &result));
   assert(result.length == strlen(payload) && !memcmp(result.bytes, payload, result.length));
   GlobalUnlock(medium.hGlobal);
   ReleaseStgMedium(&medium);
   fmt.cfFormat = CF_UNICODETEXT;
   assert(SUCCEEDED(string->lpVtbl->GetData(string, &fmt, &medium)));
   string->lpVtbl->Release(string);
   wide = (const wchar_t*)GlobalLock(medium.hGlobal);
   assert(wide && !wcscmp(wide, L"test \x2603"));
   GlobalUnlock(medium.hGlobal);
   ReleaseStgMedium(&medium);
   FreeLibrary(shell);
   key(RETROK_v, false);
}

static size_t test_write(char *dst, size_t cap, void *ctx)
{
   size_t n = strlen((const char*)ctx);
   assert(n < cap);
   memcpy(dst, ctx, n);
   return n;
}

static void test_receive(char *value, void *ctx)
{
   assert(value && !strcmp(value, (const char*)ctx));
   value[0] = 0;
}

static void test_invalid(char *value, void *ctx)
{
   (void)ctx;
   assert(!value);
}

#include "profile.inc"

int main(void)
{
   static video_frame_info_t info;
   unsigned i;
   const char *payload = "test \xe2\x98\x83";
   menu_qr_enable(true);
   assert(!menu_qr_key(true, RETROK_v, true, false));
   key(RETROK_k, true);
   assert(menu_qr_active());
   text = payload;
   key(RETROK_v, false);
   assert(!copies);
   info.dims = VIDEO_SCALE_PACK(800, 600);
   menu_qr_draw(&info);
   assert(draws == 1);
   assert(SUCCEEDED(OleInitialize(NULL)));
   test_drag(&info, payload);
   OleUninitialize();
   key(RETROK_c, true);
   assert(side);
   text = NULL;
#ifdef HAVE_CLIPBOARD_PNG_VISIT
   png_size = menu_qr_png_write(test_png, sizeof(test_png), &session.grid);
   assert(png_size && menu_qr_begin_drop());
   menu_qr_text("other", 5);
   key(RETROK_v, false);
   assert(session.decoded && session.result.length == strlen(payload));
   assert(!memcmp(session.result.bytes, payload, strlen(payload)));
   assert(menu_qr_begin_drop());
   assert(menu_qr_try_png_drop(test_png, png_size));
   png_size = 0;
#endif
   assert(menu_qr_begin_drop());
   menu_qr_text("other", 5);
   key(RETROK_v, false);
   key(RETROK_c, false);
   assert(copies == 1 && !strcmp(copied, payload));
   assert(menu_qr_begin_drop());
   menu_qr_text("a\0b", 3);
   key(RETROK_c, false);
   assert(menu_qr_begin_drop());
   menu_qr_text("\xed\xa0\x80", 3);
   key(RETROK_c, false);
   assert(copies == 1);
   assert(menu_qr_begin_drop());
   menu_qr_image(dib, side, side);
   key(RETROK_c, false);
   assert(copies == 2 && !strcmp(copied, payload));
   key(RETROK_v, true);
   for (i = 0; i < side*side; i++)
      y_plane[i] = (uint8_t)dib[i];
   menu_qr_preview(y_plane, side, side, side, true);
   key(RETROK_c, false);
   assert(copies == 3 && !strcmp(copied, payload));
   key(RETROK_v, true);
   now += 11000000;
   menu_qr_preview(dib, side, side, side*4, false);
   menu_qr_poll();
   key(RETROK_c, false);
   assert(copies == 3);
   key(RETROK_v, true);
   menu_qr_preview(dib, side, side, side*4, false);
   key(RETROK_c, false);
   assert(copies == 4 && !strcmp(copied, payload));
   key(RETROK_k, true);
   assert(!menu_qr_active());
   {
      char selection[] = "RAO1\na,0.5,0.5,rect,0.1,0.1\tB@shape/circle\n";
      assert(menu_qr_open(test_write, selection));
      assert(!menu_qr_open(NULL, NULL));
      assert(!menu_qr_consume(test_receive, selection));
      menu_qr_request_copy_image();
      menu_qr_poll();
      menu_qr_close();
      assert(menu_qr_open(NULL, NULL));
      assert(!menu_qr_consume(test_receive, selection));
      assert(menu_qr_begin_drop());
      menu_qr_text("a\0b", 3);
      assert(menu_qr_consume(test_invalid, NULL));
      memset(&session.grid, 0, sizeof(session.grid));
      i = draws;
      text = selection;
      menu_qr_request_paste(false);
      menu_qr_poll();
      text = NULL;
      menu_qr_draw(&info);
      assert(draws == i && !session.grid.bytes[0]);
      assert(menu_qr_consume(test_receive, selection));
      assert(menu_qr_begin_drop());
      menu_qr_text(selection, strlen(selection));
      assert(!session.grid.bytes[0] && menu_qr_consume(test_receive, selection));
      menu_qr_request_paste(false);
      menu_qr_poll();
      assert(!session.grid.bytes[0] && menu_qr_consume(test_receive, selection));
      assert(!menu_qr_consume(test_receive, selection));
      menu_qr_request_paste(true);
      menu_qr_poll();
      assert(test_camera.preview_on && test_camera.preview.raw && test_camera.preview.planar);
      menu_qr_preview(dib, side, side, side*4, false);
      assert(!session.grid.bytes[0] && menu_qr_consume(test_receive, selection));
      menu_qr_poll();
      assert(!test_camera.preview_on);
      test_camera_status = CAMERA_PREVIEW_DISALLOWED;
      menu_qr_request_paste(true);
      menu_qr_poll();
      assert(!test_camera.preview_on && !session.until);
      test_camera_status = CAMERA_PREVIEW_OWN;
      menu_qr_request_paste(true);
      menu_qr_poll();
      assert(test_camera.preview_on);
      now += 11000000;
      menu_qr_poll();
      assert(!test_camera.preview_on);
      test_camera.preview_on = true;
      menu_qr_request_paste(true);
      menu_qr_poll();
      menu_qr_close();
      menu_qr_poll();
      assert(test_camera.preview_on && !test_camera.preview.raw);
      test_camera.preview_on = false;
      assert(menu_qr_open(NULL, NULL));
      menu_qr_request_paste(true);
      menu_qr_poll();
      assert(test_camera.preview_on);
      menu_qr_close();
      menu_qr_poll();
      assert(!test_camera.preview_on);
   }
   profile_test();
   menu_qr_enable(false);
   assert(!menu_qr_key(true, RETROK_k, true, true));
   return 0;
}
