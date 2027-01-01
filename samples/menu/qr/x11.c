/* Run only on a private Xvfb server. XTest sends real pointer events. */
#include <assert.h>
#include <png.h>
#include "../../../gfx/common/x11_common.c"
#include <X11/extensions/XTest.h>
#include "../../../menu/menu_qr.c"
#include "camera_stub.h"
#include "drag_stub.h"

static Display *receiver;
static Window target;
static retro_time_t now;
static const char payload[] = "X11 QR \xe2\x98\x83";
static unsigned received;

uint64_t cpu_features_get(void)
{
   return 0;
}

retro_time_t cpu_features_get_time_usec(void)
{
   return now;
}

void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title, enum message_queue_icon icon,
      enum message_queue_category category)
{
   (void)prio;
   (void)duration;
   (void)flush;
   (void)title;
   (void)icon;
   (void)category;
   assert(msg && strlen(msg) == len);
}

static void reply(Atom type, long flags)
{
   XEvent e = {0};
   e.xclient.type = ClientMessage;
   e.xclient.window = g_x11_win;
   e.xclient.format = 32;
   e.xclient.message_type = type;
   e.xclient.data.l[0] = target;
   e.xclient.data.l[1] = flags;
   e.xclient.data.l[4] = g_x11_dnd_atoms[X11_DND_ACTION_COPY];
   XSendEvent(receiver, g_x11_win, False, NoEventMask, &e);
}

static void check_png(const unsigned char *data, size_t size,
      const void *expected, size_t length)
{
   png_image png = {0};
   rqr_image_t image;
   static rqr_result_t result;
   static uint8_t pixels[640*640];
   png.version = PNG_IMAGE_VERSION;
   assert(png_image_begin_read_from_memory(&png, data, size));
   assert(png.width == png.height && png.width <= 640);
   png.format = PNG_FORMAT_GRAY;
   assert(png_image_finish_read(&png, NULL, pixels, 0, NULL));
   image.width = image.height = png.width;
   image.pitch = png.width;
   image.size = png.width*png.height;
   image.format = RQR_Y8;
   image.pixels = pixels;
   assert(rqr_scan(&image, &result));
   assert(result.length == length && !memcmp(result.bytes, expected, length));
   png_image_free(&png);
}

#ifdef HAVE_CLIPBOARD_PNG_VISIT
static unsigned fallback;

bool frontend_clipboard_decode_png(const char *data, size_t size, void *userdata)
{
   (void)data;
   (void)size;
   (void)userdata;
   fallback++;
   return false;
}

static bool check_latin1(const char *text, size_t length, void *expected)
{
   return length == strlen((const char*)expected) && !strcmp(text, (const char*)expected);
}

static bool check_ascii(const char *text, size_t length, void *expected)
{
   return text == expected && length == 5;
}

static void check_text_selection(void)
{
   static const unsigned char ascii[] = "plain";
   static unsigned char latin[2050];
   static char utf8[4100];
   XSelectionRequestEvent request = {0};
   XEvent reply;
   Atom actual;
   unsigned long n, after;
   unsigned char *data = NULL;
   int format;
   unsigned i;
   const char *first;
   request.requestor = XCreateSimpleWindow(receiver, DefaultRootWindow(receiver),
         0, 0, 1, 1, 0, 0, 0);
   request.selection = XInternAtom(receiver, "CLIPBOARD", False);
   request.target = XInternAtom(receiver, "TARGETS", False);
   request.property = request.selection;
   XSync(receiver, False);

   assert(qr_copy_text());
   first = x11_clipboard_text;
   assert(first && !strcmp(first, payload));
   assert(qr_copy_text() && x11_clipboard_text != first);
   assert(qr_copy_text() && x11_clipboard_text == first);
   assert(x11_clipboard_classify() == X11_UTF8_ONLY);
   x11_clipboard_request(&request);
   XSync(g_x11_dpy, False);
   assert(XCheckTypedWindowEvent(receiver, request.requestor, SelectionNotify, &reply));
   assert(XGetWindowProperty(receiver, request.requestor, request.property,
         0, 8, True, XA_ATOM, &actual, &format, &n, &after, &data) == Success);
   assert(actual == XA_ATOM && format == 32 && n == 2 && !after);
   XFree(data);
   request.target = XA_STRING;
   x11_clipboard_request(&request);
   XSync(g_x11_dpy, False);
   assert(XCheckTypedWindowEvent(receiver, request.requestor, SelectionNotify, &reply));
   assert(reply.xselection.property == None);

   for (i = 0; i < sizeof(latin) - 1; i++)
   {
      latin[i] = 128 + i % 128;
      utf8[2*i] = 0xc0 | (latin[i] >> 6);
      utf8[2*i+1] = 0x80 | (latin[i] & 63);
   }
   assert(x11_clipboard_offer(utf8, NULL, NULL));
   assert(x11_clipboard_classify() == X11_LATIN1);
   x11_clipboard_request(&request);
   XSync(g_x11_dpy, False);
   assert(XCheckTypedWindowEvent(receiver, request.requestor, SelectionNotify, &reply));
   assert(XGetWindowProperty(receiver, request.requestor, request.property,
         0, 4096, True, XA_STRING, &actual, &format, &n, &after, &data) == Success);
   assert(actual == XA_STRING && format == 8 && n == sizeof(latin)-1 && !after);
   assert(!memcmp(data, latin, n));
   assert(x11_clipboard_read_latin1(data, n, check_latin1, utf8));
   XFree(data);
   assert(x11_clipboard_read_latin1((const unsigned char*)"caf\xe9", 4,
         check_latin1, (void*)"caf\xc3\xa9"));
   assert(x11_clipboard_read_latin1(ascii, 5, check_ascii, (void*)ascii));
   assert(x11_clipboard_offer((const char*)ascii, NULL, NULL));
   assert(x11_clipboard_classify() == X11_ASCII);
   assert(x11_clipboard_send_latin1(request.requestor, request.property));
   XSync(g_x11_dpy, False);
   assert(XGetWindowProperty(receiver, request.requestor, request.property,
         0, 8, True, XA_STRING, &actual, &format, &n, &after, &data) == Success);
   assert(n == 5 && !memcmp(data, ascii, n));
   XFree(data);
   XDestroyWindow(receiver, request.requestor);
   x11_clipboard_clear();
}

static void check_clipboard(void)
{
   void *first;
   menu_qr_enable(true);
   check_text_selection();
   assert(qr_copy_image());
   assert(x11_clipboard_binary_size && x11_clipboard_owner);
   first = x11_clipboard_owner;
   assert(qr_copy_image() && x11_clipboard_owner != first);
   assert(qr_copy_image() && x11_clipboard_owner == first);
   assert(qr_paste() && !fallback);
   assert(session.decoded && session.result.length == strlen(payload));
   assert(!memcmp(session.result.bytes, payload, strlen(payload)));
   ((uint8_t*)x11_clipboard_owner)[49] ^= 1;
   assert(!qr_paste() && fallback == 1);
   x11_clipboard_clear();
}
#endif

static void check_large_image(void)
{
   static uint8_t bytes[2953];
   unsigned i, len;
   for (i = 0; i < sizeof(bytes); i++)
      bytes[i] = (uint8_t)i;
   assert(rqr_encode(&session.grid, &session.work.scratch, bytes, sizeof(bytes), RQR_LOW));
   len = menu_qr_png_write(NULL, 0, &session.grid);
   assert(len && len <= sizeof(qr_transfer_bytes));
   qr_transfer_bytes[48] = 0xff;
   assert(!menu_qr_png_write(qr_transfer_bytes, len-1, &session.grid));
   assert(qr_transfer_bytes[48] == 0xff);
   assert(menu_qr_png_write(qr_transfer_bytes, len, &session.grid) == len);
   check_png(qr_transfer_bytes, len, bytes, sizeof(bytes));
   assert(menu_qr_begin_drop());
   assert(!menu_qr_try_png_drop(qr_transfer_bytes, len-1));
   qr_transfer_bytes[16] ^= 1;
   assert(!menu_qr_try_png_drop(qr_transfer_bytes, len));
   qr_transfer_bytes[16] ^= 1;
   qr_transfer_bytes[49] ^= 1;
   assert(!menu_qr_try_png_drop(qr_transfer_bytes, len));
   qr_transfer_bytes[49] ^= 1;
   assert(!menu_qr_begin_drop());
   assert(menu_qr_try_png_drop(qr_transfer_bytes, len));
   assert(session.decoded && session.result.length == sizeof(bytes));
   assert(!memcmp(session.result.bytes, bytes, sizeof(bytes)));
   assert(menu_qr_begin_drop());
   menu_qr_image(NULL, 0, 0);
}

static void pump(bool text, bool accept)
{
   const Atom *a = g_x11_dnd_atoms;
   Atom fmt = a[text ? X11_DND_UTF8 : X11_DND_PNG];
   unsigned pass;
   XEvent e;
   for (pass = 0; pass < 6; pass++)
   {
      XSync(g_x11_dpy, False);
      while (XPending(g_x11_dpy))
      {
         XNextEvent(g_x11_dpy, &e);
         x11_qr_event(&e);
      }
      XSync(g_x11_dpy, False);
      XSync(receiver, False);
      while (XPending(receiver))
      {
         XNextEvent(receiver, &e);
         if (e.type == ClientMessage)
         {
            Atom type = e.xclient.message_type;
            if (type == a[X11_DND_ENTER])
               assert((Atom)e.xclient.data.l[2] == fmt);
            if (type == a[X11_DND_POSITION])
               reply(a[X11_DND_STATUS], accept ? 3 : 0);
            if (type == a[X11_DND_DROP])
            {
               assert(accept);
               XConvertSelection(receiver, a[X11_DND_SELECTION], fmt, fmt,
                     target, e.xclient.data.l[2]);
            }
         }
         if (e.type == SelectionNotify)
         {
            unsigned char *data = NULL;
            int bits;
            Atom actual;
            unsigned long n, left;
            assert(e.xselection.property == fmt);
            assert(XGetWindowProperty(receiver, target, fmt, 0, 16384, True,
                     fmt, &actual, &bits, &n, &left, &data) == Success);
            assert(actual == fmt && bits == 8 && !left && data);
            if (text)
               assert(n == strlen(payload) && !memcmp(data, payload, n));
            else
               check_png(data, n, payload, strlen(payload));
            XFree(data);
            received++;
            reply(a[X11_DND_FINISHED], 1);
         }
      }
      XSync(receiver, False);
   }
}

static void drag(bool text, bool accept)
{
   Display *d = g_x11_dpy;
   unsigned before = received;
   KeyCode shift = XKeysymToKeycode(d, XK_Shift_L);
   XTestFakeMotionEvent(d, 0, 150, 150, 0);
   if (text)
      XTestFakeKeyEvent(d, shift, True, 0);
   XTestFakeButtonEvent(d, Button1, True, 0);
   pump(text, accept);
   assert(qr_drag.ticket && !qr_drag.transfer);
   XTestFakeMotionEvent(d, 0, 152, 151, 0);
   pump(text, accept);
   assert(!qr_drag.transfer);
   XTestFakeMotionEvent(d, 0, 500, 140, 0);
   XTestFakeButtonEvent(d, Button1, False, 0);
   if (text)
      XTestFakeKeyEvent(d, shift, False, 0);
   pump(text, accept);
   assert(!qr_drag.ticket && received == before + (accept ? 1 : 0));
   assert(XGetSelectionOwner(d, g_x11_dnd_atoms[X11_DND_SELECTION]) == None);
}

static void cancel_drag(void)
{
   Display *d = g_x11_dpy;
   KeyCode escape = XKeysymToKeycode(d, XK_Escape);
   XSetInputFocus(d, g_x11_win, RevertToParent, CurrentTime);
   XTestFakeMotionEvent(d, 0, 150, 150, 0);
   XTestFakeButtonEvent(d, Button1, True, 0);
   pump(false, true);
   XTestFakeMotionEvent(d, 0, 510, 100, 0);
   pump(false, true);
   assert(qr_drag.accepted);
   XTestFakeKeyEvent(d, escape, True, 0);
   XTestFakeKeyEvent(d, escape, False, 0);
   XTestFakeButtonEvent(d, Button1, False, 0);
   pump(false, true);
   assert(!qr_drag.ticket && received == 2);
}

static void lose_selection(void)
{
   Display *d = g_x11_dpy;
   Atom selection = g_x11_dnd_atoms[X11_DND_SELECTION];
   XTestFakeMotionEvent(d, 0, 150, 150, 0);
   XTestFakeButtonEvent(d, Button1, True, 0);
   pump(false, true);
   XTestFakeMotionEvent(d, 0, 510, 100, 0);
   pump(false, true);
   assert(qr_drag.accepted);
   XSetSelectionOwner(receiver, selection, target, CurrentTime);
   XSync(receiver, False);
   pump(false, true);
   assert(!qr_drag.ticket && XGetSelectionOwner(d, selection) == target);
   XTestFakeButtonEvent(d, Button1, False, 0);
   XSetSelectionOwner(receiver, selection, None, CurrentTime);
   pump(false, true);
}

static void lost_target(bool destroy)
{
   Display *d = g_x11_dpy;
   XEvent e;
   XTestFakeMotionEvent(d, 0, 150, 150, 0);
   XTestFakeButtonEvent(d, Button1, True, 0);
   pump(false, true);
   XTestFakeMotionEvent(d, 0, 520, 120, 0);
   XTestFakeButtonEvent(d, Button1, False, 0);
   XSync(d, False);
   while (XPending(d))
   {
      XNextEvent(d, &e);
      x11_qr_event(&e);
   }
   assert(qr_drag.waiting && qr_drag.released);
   if (destroy)
      XDestroyWindow(receiver, target);
   XSync(receiver, False);
   now += 2000000;
   x11_qr_tick();
   assert(!qr_drag.ticket && received == 2);
   assert(XGetSelectionOwner(d, g_x11_dnd_atoms[X11_DND_SELECTION]) == None);
   XSync(receiver, True);
}

int main(void)
{
   Atom version = 5, clipboard;
   Window root;
   Display *d;
   if (!getenv("RQR_PRIVATE_XVFB"))
      return 77;
   d = g_x11_dpy = XOpenDisplay(NULL);
   receiver = XOpenDisplay(NULL);
   assert(d && receiver);
   root = DefaultRootWindow(d);
   g_x11_win = XCreateSimpleWindow(d, root, 0, 0, 300, 300, 0, 0, 0);
   target = XCreateSimpleWindow(receiver, root, 400, 0, 300, 300, 0, 0, 0);
   XSelectInput(d, g_x11_win, ButtonPressMask | ButtonReleaseMask | KeyPressMask);
   XMapWindow(d, g_x11_win);
   XMapWindow(receiver, target);
   x11_install_quit_atom();
   XChangeProperty(receiver, target, g_x11_dnd_atoms[X11_DND_AWARE], XA_ATOM,
         32, PropModeReplace, (unsigned char*)&version, 1);
   clipboard = XInternAtom(receiver, "CLIPBOARD", False);
   XSetSelectionOwner(receiver, clipboard, target, CurrentTime);
   XSync(receiver, False);
   retro_atomic_store_relaxed_int(&g_x11_size, VIDEO_SCALE_PACK(300, 300));
   retro_atomic_store_release_int(&qr_active, 1);
   assert(menu_qr_begin_drop());
   menu_qr_text(payload, strlen(payload));
   session.dims = VIDEO_SCALE_PACK(300, 300);
   session.side = 290;
   session.ticket = 1;
   drag(false, true);
   drag(true, true);
   drag(false, false);
   cancel_drag();
   lose_selection();
   lost_target(false);
   assert(XGetSelectionOwner(d, clipboard) == target);
   lost_target(true);
#ifdef HAVE_CLIPBOARD_PNG_VISIT
   check_clipboard();
#endif
   check_large_image();
   XCloseDisplay(receiver);
   XCloseDisplay(d);
   return 0;
}
