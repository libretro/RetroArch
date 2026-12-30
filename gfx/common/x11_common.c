/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include "../../frontend/clipboard.h"
#include <poll.h>
#include <unistd.h>

#include <X11/Xatom.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_XINERAMA
#include <X11/extensions/Xinerama.h>
#include "xinerama_common.h"
#endif

#include "x11_common.h"
#include "x11_monitors.h"

#ifdef HAVE_XRANDR
#include <X11/extensions/randr.h>
#endif

#ifdef HAVE_XF86VM
#include <X11/extensions/xf86vmode.h>
#endif

#if defined(HAVE_VIDEO_WINDOWS) && defined(HAVE_XCB)
#include <X11/Xlib-xcb.h>
#include <xcb/xcb.h>
#include <xcb/xcbext.h>
#endif

#include <encodings/utf.h>
#include <features/features_cpu.h>
#include <retro_atomic.h>
#include <compat/strl.h>

#include "dbus_common.h"

#include "../../frontend/frontend_driver.h"
#include "../../input/input_driver.h"
#include "../../input/input_keymaps.h"
#include "../../input/common/input_x11_common.h"
#include "../../configuration.h"
#include "../../verbosity.h"

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

/* The icon every X11 context's window and screen window sets: width,
 * height, then ARGB pixels, as longs because _NET_WM_ICON is format 32. */
const unsigned long x11_retroarch_icon[] = {
   16, 16,
0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,
0x00000000,0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xfff2f2f2,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0xfff2f2f2,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,0x00000000,
0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000
};
const size_t x11_retroarch_icon_len =
      sizeof(x11_retroarch_icon) / sizeof(*x11_retroarch_icon);

#define _NET_WM_STATE_REMOVE                 0
#define _NET_WM_STATE_ADD                    1
#define MOVERESIZE_GRAVITY_CENTER            5
#define MOVERESIZE_X_SHIFT                   8
#define MOVERESIZE_Y_SHIFT                   9

#define V_DBLSCAN                            0x20

/* TODO/FIXME - globals */
/* Whether the pointer is inside the window. Written by the event pump
 * in x11_alive(), which runs on the video thread under the threaded
 * wrapper, and read by the input driver's poll on the runloop thread. */
retro_atomic_int_t g_x11_entered;
/* Keyboard focus on the window itself, from FocusIn/FocusOut. */
static retro_atomic_int_t g_x11_focused;
/* The window's size as VIDEO_SCALE_PACK, 0 while unknown. Written by
 * the event pump and read by the input driver's poll on the runloop
 * thread, so it is one word. */
retro_atomic_int_t g_x11_size;
#ifdef HAVE_VIDEO_WINDOWS
/* By screen, its window once the server has mapped it, else None: the
 * input driver takes that window's keys too. Written by the event
 * pump, read by the input driver's poll. */
retro_atomic_int_t g_x11_key_windows[RETRO_VIDEO_VIEWS_MAX];
/* ... and the generation it was made with, stored before it */
retro_atomic_int_t g_x11_key_window_gens[RETRO_VIDEO_VIEWS_MAX];
#endif
Display *g_x11_dpy                          = NULL;
unsigned g_x11_screen                       = 0;
Window   g_x11_win                          = None;
static const char *x11_clipboard_text;
static size_t x11_clipboard_length;
enum x11_text_kind { X11_UNCHECKED, X11_ASCII, X11_LATIN1, X11_UTF8_ONLY };
static enum x11_text_kind x11_clipboard_kind;
#ifdef HAVE_CLIPBOARD_PNG_WRITE
static size_t x11_clipboard_binary_size;
static Atom x11_clipboard_binary_type;
#endif
static void *x11_clipboard_owner;
static frontend_clipboard_release_t x11_clipboard_release;

static void x11_clipboard_clear(void)
{
   if (x11_clipboard_release)
      x11_clipboard_release(x11_clipboard_owner);
   x11_clipboard_release = NULL;
   x11_clipboard_owner = NULL;
#ifdef HAVE_CLIPBOARD_PNG_WRITE
   x11_clipboard_binary_size = 0;
#endif
   x11_clipboard_text = NULL;
}

bool x11_clipboard_active(void)
{
   return g_x11_dpy && g_x11_win;
}

bool x11_clipboard_offer(const char *text, void *owner, frontend_clipboard_release_t release)
{
   Atom selection = XInternAtom(g_x11_dpy, "CLIPBOARD", False);
   size_t length = text ? strlen(text) : 0;
   /* One property per transfer. Leave ownership alone for larger values. */
   if (!text || length > (size_t)(XMaxRequestSize(g_x11_dpy) - 8) * 4)
      return false;
   XSetSelectionOwner(g_x11_dpy, selection, g_x11_win, CurrentTime);
   if (XGetSelectionOwner(g_x11_dpy, selection) != g_x11_win)
      return false;
   x11_clipboard_clear();
   x11_clipboard_owner = owner;
   x11_clipboard_release = release;
   x11_clipboard_text = text;
   x11_clipboard_length = length;
   x11_clipboard_kind = X11_UNCHECKED;
   return true;
}

#ifdef HAVE_CLIPBOARD_PNG_WRITE
bool x11_clipboard_offer_binary(const char *mime, uint8_t *bytes, size_t size,
      frontend_clipboard_release_t release)
{
   Atom selection = XInternAtom(g_x11_dpy, "CLIPBOARD", False);
   XSetSelectionOwner(g_x11_dpy, selection, g_x11_win, CurrentTime);
   if (XGetSelectionOwner(g_x11_dpy, selection) != g_x11_win)
      return false;
   x11_clipboard_clear();
   x11_clipboard_binary_type = XInternAtom(g_x11_dpy, mime, False);
   x11_clipboard_owner = bytes;
   x11_clipboard_release = release;
   x11_clipboard_binary_size = size;
   return true;
}

bool x11_clipboard_offer_png(uint8_t *png, size_t size,
      frontend_clipboard_release_t release)
{
   return x11_clipboard_offer_binary("image/png", png, size, release);
}
#endif

/* The selection is immutable. Classify it once, without materializing
 * an ISO-8859-1 copy just to answer TARGETS. */
static enum x11_text_kind x11_clipboard_classify(void)
{
   const unsigned char *src = (const unsigned char*)x11_clipboard_text;
   enum x11_text_kind kind = X11_ASCII;
   if (x11_clipboard_kind != X11_UNCHECKED)
      return x11_clipboard_kind;
   while (*src)
   {
      if (*src < 128)
         src++;
      else if ((*src == 0xc2 || *src == 0xc3) && (src[1] & 0xc0) == 0x80)
      {
         kind = X11_LATIN1;
         src += 2;
      }
      else
      {
         kind = X11_UTF8_ONLY;
         break;
      }
   }
   x11_clipboard_kind = kind;
   return kind;
}

static bool x11_clipboard_send_latin1(Window window, Atom prop)
{
   const unsigned char *src = (const unsigned char*)x11_clipboard_text;
   enum x11_text_kind kind = x11_clipboard_classify();
   unsigned char bytes[1024];
   int mode = PropModeReplace;
   if (kind == X11_UTF8_ONLY)
      return false;
   if (kind == X11_ASCII)
   {
      XChangeProperty(g_x11_dpy, window, prop, XA_STRING, 8,
            mode, src, (int)x11_clipboard_length);
      return true;
   }
   while (*src)
   {
      unsigned n = 0;
      while (*src && n < sizeof(bytes))
      {
         if (*src < 128)
            bytes[n++] = *src++;
         else
         {
            bytes[n++] = ((*src & 3) << 6) | (src[1] & 63);
            src += 2;
         }
      }
      XChangeProperty(g_x11_dpy, window, prop, XA_STRING, 8, mode, bytes, n);
      mode = PropModeAppend;
   }
   return true;
}

static void x11_clipboard_request(XSelectionRequestEvent *request)
{
   XEvent reply = {0};
   Atom targets = XInternAtom(g_x11_dpy, "TARGETS", False);
   Atom utf8 = XInternAtom(g_x11_dpy, "UTF8_STRING", False);
   Atom prop = request->property ? request->property : request->target;
   reply.xselection.type = SelectionNotify;
   reply.xselection.selection = request->selection;
   reply.xselection.requestor = request->requestor;
   reply.xselection.time = request->time;
   reply.xselection.target = request->target;
#ifdef HAVE_CLIPBOARD_PNG_WRITE
   if (x11_clipboard_binary_size && request->selection == XInternAtom(g_x11_dpy, "CLIPBOARD", False))
   {
      Atom binary = x11_clipboard_binary_type;
      if (request->target == targets)
      {
         Atom types[2];
         types[0] = targets;
         types[1] = binary;
         XChangeProperty(g_x11_dpy, request->requestor, prop, XA_ATOM, 32,
               PropModeReplace, (unsigned char*)types, 2);
         reply.xselection.property = prop;
      }
      else if (request->target == binary)
      {
         size_t pos = 0;
         size_t limit = (size_t)(XMaxRequestSize(g_x11_dpy) - 8) * 4;
         while (pos < x11_clipboard_binary_size)
         {
            size_t chunk = MIN(limit, x11_clipboard_binary_size - pos);
            XChangeProperty(g_x11_dpy, request->requestor, prop, binary, 8,
                  pos ? PropModeAppend : PropModeReplace,
                  (unsigned char*)x11_clipboard_owner + pos, chunk);
            pos += chunk;
         }
         reply.xselection.property = prop;
      }
   }
   else
#endif
   if (x11_clipboard_text && request->selection == XInternAtom(g_x11_dpy, "CLIPBOARD", False))
   {
      if (request->target == targets)
      {
         bool latin1 = x11_clipboard_classify() != X11_UTF8_ONLY;
         Atom types[3];
         types[0] = targets;
         types[1] = utf8;
         types[2] = XA_STRING;
         XChangeProperty(g_x11_dpy, request->requestor, prop, XA_ATOM,
               32, PropModeReplace, (unsigned char*)types, latin1 ? 3 : 2);
         reply.xselection.property = prop;
      }
      else if (request->target == XA_STRING)
      {
         if (x11_clipboard_send_latin1(request->requestor, prop))
            reply.xselection.property = prop;
      }
      else if (request->target == utf8)
      {
         XChangeProperty(g_x11_dpy, request->requestor, prop, utf8, 8,
               PropModeReplace, (unsigned char*)x11_clipboard_text, (int)x11_clipboard_length);
         reply.xselection.property = prop;
      }
   }
   XSendEvent(g_x11_dpy, request->requestor, False, 0, &reply);
   XFlush(g_x11_dpy);
}

static Bool x11_clipboard_notify(Display *dpy, XEvent *event, XPointer arg)
{
   return event->type == SelectionNotify && event->xselection.requestor == *(Window*)arg;
}

/* ICCCM INCR: deleting each property invites the owner to send the
 * next chunk; a zero-length property ends the transfer. Only consume
 * notifications for our private requestor. */
struct x11_property_match
{
   Window window;
   Atom property;
};

static Bool x11_clipboard_property(Display *dpy, XEvent *event, XPointer arg)
{
   struct x11_property_match *match = (struct x11_property_match*)arg;
   return event->type == PropertyNotify && event->xproperty.window == match->window &&
         event->xproperty.atom == match->property &&
         event->xproperty.state == PropertyNewValue;
}

static unsigned char *x11_clipboard_chunks(Window window, Atom prop, Atom target,
      size_t *length)
{
   size_t size = 0, cap = 0;
   unsigned char *buf = NULL;
   retro_time_t deadline = cpu_features_get_time_usec() + 2000000;
   XEvent event;
   struct x11_property_match match;
   *length = 0;
   match.window   = window;
   match.property = prop;
   /* Discard the notification for the initial size before inviting data. */
   while (XCheckIfEvent(g_x11_dpy, &event, x11_clipboard_property, (XPointer)&match)) { }
   XDeleteProperty(g_x11_dpy, window, prop);
   XFlush(g_x11_dpy);
   while (cpu_features_get_time_usec() < deadline)
   {
      struct pollfd fd;
      Atom type;
      int bits;
      unsigned long len, extra;
      unsigned char *chunk = NULL;
      if (!XCheckIfEvent(g_x11_dpy, &event, x11_clipboard_property, (XPointer)&match))
      {
         fd.fd = ConnectionNumber(g_x11_dpy);
         fd.events = POLLIN;
         fd.revents = 0;
         if (poll(&fd, 1, 25) < 0 && errno != EINTR)
            break;
         continue;
      }
      if (XGetWindowProperty(g_x11_dpy, window, prop, 0, 4*1024*1024, True,
               target, &type, &bits, &len, &extra, &chunk) != Success ||
            type != target || bits != 8 || extra || len > 64*1024*1024 - size)
      {
         if (chunk)
            XFree(chunk);
         break;
      }
      if (!len)
      {
         if (chunk)
            XFree(chunk);
         *length = size;
         return buf;
      }
      if (size + len > cap)
      {
         unsigned char *next;
         cap = cap ? cap * 2 : len;
         if (cap < size + len)
            cap = size + len;
         next = (unsigned char*)realloc(buf, cap);
         if (!next)
         {
            XFree(chunk);
            break;
         }
         buf = next;
      }
      memcpy(buf + size, chunk, len);
      size += len;
      XFree(chunk);
   }
   free(buf);
   return NULL;
}

/* XGetWindowProperty supplies a trailing zero. Lend ASCII directly;
 * only a high byte requires a separate UTF-8 destination. */
static bool x11_clipboard_read_latin1(const unsigned char *data, size_t len,
      frontend_clipboard_reader_t reader, void *userdata)
{
   char local[512];
   size_t i = 0, prefix, extra = 0;
   char *result, *out;
   bool ok;
   while (i < len && data[i] && data[i] < 128)
      i++;
   if (i == len || !data[i])
      return reader((const char*)data, i, userdata);
   prefix = i;
   for (; i < len && data[i]; i++)
      extra += data[i] >= 128;
   len = i;
   result = len + extra < sizeof(local) ? local : (char*)malloc(len + extra + 1);
   if (!result)
      return false;
   memcpy(result, data, prefix);
   out = result + prefix;
   for (i = prefix; i < len; i++)
   {
      if (data[i] < 128)
         *out++ = data[i];
      else
      {
         *out++ = 0xc0 | (data[i] >> 6);
         *out++ = 0x80 | (data[i] & 63);
      }
   }
   *out = 0;
   ok = reader(result, out - result, userdata);
   if (result != local)
      free(result);
   return ok;
}

bool x11_clipboard_read_format(const char *mime, frontend_clipboard_reader_t reader, void *userdata)
{
   Atom selection = XInternAtom(g_x11_dpy, "CLIPBOARD", False);
   Window owner = XGetSelectionOwner(g_x11_dpy, selection);
   Atom utf8 = XInternAtom(g_x11_dpy, "UTF8_STRING", False);
   Atom target = mime ? XInternAtom(g_x11_dpy, mime, False) : utf8;
   Window window;
   XEvent event;
   bool ok = false;
   retro_time_t deadline;
   if (!owner)
      return false;
   if (owner == g_x11_win)
   {
#ifdef HAVE_CLIPBOARD_PNG_WRITE
      if (x11_clipboard_binary_size)
         return mime && target == x11_clipboard_binary_type && reader(
               (const char*)x11_clipboard_owner, x11_clipboard_binary_size, userdata);
#endif
      return !mime && x11_clipboard_text && reader(x11_clipboard_text, x11_clipboard_length, userdata);
   }
   window = XCreateSimpleWindow(g_x11_dpy, DefaultRootWindow(g_x11_dpy),
         0, 0, 1, 1, 0, 0, 0);
   if (mime)
      XSelectInput(g_x11_dpy, window, PropertyChangeMask);
   XConvertSelection(g_x11_dpy, selection, target, selection, window, CurrentTime);
   XFlush(g_x11_dpy);
   deadline = cpu_features_get_time_usec() + 500000;
   while (cpu_features_get_time_usec() < deadline)
   {
      struct pollfd fd;
      fd.fd = ConnectionNumber(g_x11_dpy);
      fd.events = POLLIN;
      fd.revents = 0;
      if (XCheckIfEvent(g_x11_dpy, &event, x11_clipboard_notify, (XPointer)&window))
      {
         Atom type = None;
         int format;
         unsigned long len, extra;
         unsigned char *data = NULL;
         if (!event.xselection.property && target == utf8)
         {
            target = XA_STRING;
            XConvertSelection(g_x11_dpy, selection, target, selection, window, CurrentTime);
            XFlush(g_x11_dpy);
            continue;
         }
         if (event.xselection.property == selection &&
               XGetWindowProperty(g_x11_dpy, window, selection, 0, 4*1024*1024,
                  True, target, &type, &format, &len, &extra, &data) == Success &&
               type == target && format == 8 && !extra && data)
         {
            if (mime)
               ok = reader((const char*)data, len, userdata);
            else if (target == utf8)
               ok = reader((const char*)data, strlen((const char*)data), userdata);
            else
               ok = x11_clipboard_read_latin1(data, len, reader, userdata);
         }
         else if (mime && event.xselection.property == selection &&
               type == XInternAtom(g_x11_dpy, "INCR", False))
         {
            size_t size;
            unsigned char *bytes = x11_clipboard_chunks(window, selection, target, &size);
            if (bytes)
            {
               ok = reader((const char*)bytes, size, userdata);
               free(bytes);
            }
         }
         if (data)
            XFree(data);
         break;
      }
      if (poll(&fd, 1, 25) < 0 && errno != EINTR)
         break;
   }
   XDestroyWindow(g_x11_dpy, window);
   return ok;
}

bool x11_clipboard_read(frontend_clipboard_reader_t reader, void *userdata)
{
   return x11_clipboard_read_format(NULL, reader, userdata);
}

Colormap g_x11_cmap;

/* TODO/FIXME - static globals */
#ifdef HAVE_XF86VM
static XF86VidModeModeInfo desktop_mode;
#endif
static bool xdg_screensaver_available       = true;
/* Whether the window is mapped - the compositor or WM has it on
 * screen. Written only by MapNotify and UnmapNotify below, and once at
 * input-context creation; nothing to do with keyboard focus, which
 * is g_x11_focused. */
static bool g_x11_mapped                    = false;
static bool g_x11_true_full                 = false;
/* The window manager takes the window to fullscreen and back */
static retro_atomic_int_t g_x11_fs_in_place;
/* The windowed size last asked for, 0 while the window never had one */
static unsigned g_x11_windowed_dims;
static Atom XA_NET_WM_STATE;
static Atom XA_NET_WM_STATE_FULLSCREEN;
static Atom XA_NET_MOVERESIZE_WINDOW;
static Atom g_x11_quit_atom;
#if defined(HAVE_VIDEO_WINDOWS) && defined(HAVE_XCB)
/* _NET_WM_STATE, then the states that are not a normal window's */
static Atom x11_video_window_states[5];
#endif
#ifdef HAVE_MENU
enum x11_dnd_atom
{
   X11_DND_AWARE = 0,
   X11_DND_ENTER,
   X11_DND_POSITION,
   X11_DND_STATUS,
   X11_DND_LEAVE,
   X11_DND_DROP,
   X11_DND_FINISHED,
   X11_DND_SELECTION,
   X11_DND_TYPE_LIST,
   X11_DND_ACTION_COPY,
#ifdef HAVE_RQR
   X11_DND_PROXY,
   X11_DND_TARGETS,
#endif
   X11_DND_PNG,
   X11_DND_JPEG,
   X11_DND_WEBP,
   X11_DND_GIF,
   X11_DND_URI_LIST,
   X11_DND_UTF8,
   X11_DND_TEXT_UTF8,
   X11_DND_TEXT,
   X11_DND_ATOM_LAST
};
static Atom   g_x11_dnd_atoms[X11_DND_ATOM_LAST];
static int g_x11_dnd_x = -1, g_x11_dnd_y = -1;
static Window g_x11_dnd_source              = None;
static Atom   g_x11_dnd_target              = None;
#ifdef HAVE_RQR
#include "x11_qr_drag.h"
#endif
#endif
static XIM g_x11_xim;
static XIC g_x11_xic;

static enum retro_key x11_keysym_lut[RETROK_LAST];
static unsigned *x11_keysym_rlut            = NULL;
static unsigned x11_keysym_rlut_size        = 0;

static void x11_hide_mouse(Display *dpy, Window win)
{
   Cursor no_ptr;
   Pixmap bm_no;
   XColor black, dummy;
   static char bm_no_data[] = {0, 0, 0, 0, 0, 0, 0, 0};
   Colormap colormap        = DefaultColormap(dpy, DefaultScreen(dpy));

   if (!XAllocNamedColor(dpy, colormap, "black", &black, &dummy))
      return;

   bm_no  = XCreateBitmapFromData(dpy, win, bm_no_data, 8, 8);
   no_ptr = XCreatePixmapCursor(dpy, bm_no, bm_no, &black, &black, 0, 0);

   XDefineCursor(dpy, win, no_ptr);
   XFreeCursor(dpy, no_ptr);

   if (bm_no != None)
      XFreePixmap(dpy, bm_no);

   XFreeColors(dpy, colormap, &black.pixel, 1, 0);
}

void x11_show_mouse(void *data, bool state)
{
   Display *dpy = g_x11_dpy;
   Window   win = g_x11_win;
   if (state)
      XUndefineCursor(dpy, win);
   else
      x11_hide_mouse(dpy, win);
}

static void x11_set_net_wm_state(Display *dpy, Window win, long action)
{
   XEvent xev                 = {0};

   XA_NET_WM_STATE            = XInternAtom(dpy, "_NET_WM_STATE", False);
   XA_NET_WM_STATE_FULLSCREEN = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);

   xev.xclient.type           = ClientMessage;
   xev.xclient.send_event     = True;
   xev.xclient.message_type   = XA_NET_WM_STATE;
   xev.xclient.window         = win;
   xev.xclient.format         = 32;
   xev.xclient.data.l[0]      = action;
   xev.xclient.data.l[1]      = XA_NET_WM_STATE_FULLSCREEN;

   XSendEvent(dpy, DefaultRootWindow(dpy), False,
         SubstructureRedirectMask | SubstructureNotifyMask,
         &xev);
}

void x11_set_net_wm_fullscreen(Display *dpy, Window win)
{
   x11_set_net_wm_state(dpy, win, _NET_WM_STATE_ADD);
}

void x11_unset_net_wm_fullscreen(Display *dpy, Window win)
{
   x11_set_net_wm_state(dpy, win, _NET_WM_STATE_REMOVE);
}

/* Set the fullscreen state on the window before it is shown.
 * On GNOME + X11 (Mutter), fullscreen works properly when the
 * window carries the fullscreen hint as it is being mapped */
void x11_set_net_wm_fullscreen_hint(Display *dpy, Window win)
{
   Atom states[1]             = {0};

   XA_NET_WM_STATE            = XInternAtom(dpy, "_NET_WM_STATE", False);
   XA_NET_WM_STATE_FULLSCREEN = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
   states[0]                  = XA_NET_WM_STATE_FULLSCREEN;

   XChangeProperty(dpy, win, XA_NET_WM_STATE, XA_ATOM, 32,
         PropModeReplace, (const unsigned char*)states,
         sizeof(states) / sizeof(*states));
}

/* Try to be nice to tiling WMs if possible. */

void x11_move_window(Display *dpy, Window win, int x, int y,
      unsigned width, unsigned height)
{
   XEvent xev               = {0};

   XA_NET_MOVERESIZE_WINDOW = XInternAtom(dpy,
		   "_NET_MOVERESIZE_WINDOW", False);

   xev.xclient.type         = ClientMessage;
   xev.xclient.send_event   = True;
   xev.xclient.message_type = XA_NET_MOVERESIZE_WINDOW;
   xev.xclient.window       = win;
   xev.xclient.format       = 32;
   xev.xclient.data.l[0]    = (1 << MOVERESIZE_X_SHIFT)
      | (1 << MOVERESIZE_Y_SHIFT);
   xev.xclient.data.l[1]    = x;
   xev.xclient.data.l[2]    = y;

   XSendEvent(dpy, DefaultRootWindow(dpy), False,
         SubstructureRedirectMask | SubstructureNotifyMask,
         &xev);
}

static void x11_set_window_class(Display *dpy, Window win)
{
   XClassHint hint;

   hint.res_name   = (char*)"retroarch"; /* Broken header. */
   hint.res_class  = (char*)"retroarch";
   XSetClassHint(dpy, win, &hint);
}

static void x11_set_window_pid(Display *dpy, Window win)
{
    long scret     = 0;
    char *hostname = NULL;
    pid_t pid      = getpid();

    XChangeProperty(dpy, win, XInternAtom(dpy, "_NET_WM_PID", False),
        XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&pid, 1);

    errno = 0;
    if ((scret = sysconf(_SC_HOST_NAME_MAX)) == -1 && errno)
        return;
    if (!(hostname = (char*)malloc(scret + 1)))
        return;

    if (gethostname(hostname, scret + 1) == -1)
        RARCH_WARN("[X11] Failed to get hostname.\n");
    else
        XChangeProperty(dpy, win, XA_WM_CLIENT_MACHINE, XA_STRING, 8,
            PropModeReplace, (unsigned char *)hostname, (int)strlen(hostname));
    free(hostname);
}

void x11_set_window_attr(Display *dpy, Window win)
{
   x11_set_window_class(dpy, win);
   x11_set_window_pid(dpy, win);
}

#if defined(HAVE_XSCRNSAVER) && defined(HAVE_DYLIB)
#include <dynamic/dylib.h>

typedef Bool (*xss_query_extension_t)(Display*, int*, int*);
typedef Status (*xss_query_version_t)(Display*, int*, int*);
typedef void (*xss_suspend_t)(Display*, Bool);

typedef struct
{
   dylib_t lib;
   xss_query_extension_t query_extension;
   xss_query_version_t query_version;
   xss_suspend_t suspend;
} xss_t;

/* libXss is loaded on first use, so the binary starts where it is
 * absent. A threaded video driver asks from its own thread; whoever
 * loads first publishes. */
#ifdef RETRO_ATOMIC_HAS_PTR
static retro_atomic_ptr_t xss_published;
#else
static xss_t *xss_published;
#endif

#define XSS_SYM(field, name) \
   if (!(sym = dylib_proc(t->lib, name))) \
      goto fail; \
   memcpy(&t->field, &sym, sizeof(sym))

static xss_t *xss_load(void)
{
   function_t sym;
   xss_t *t = (xss_t*)calloc(1, sizeof(*t));

   if (!t)
      return NULL;
   t->lib = dylib_load("libXss.so.1");
#ifdef __OpenBSD__
   /* OpenBSD's sonames carry its own version numbers. */
   if (!t->lib)
      t->lib = dylib_load("libXss.so");
#endif
   if (!t->lib)
   {
      free(t);
      return NULL;
   }

   XSS_SYM(query_extension, "XScreenSaverQueryExtension");
   XSS_SYM(query_version,   "XScreenSaverQueryVersion");
   XSS_SYM(suspend,         "XScreenSaverSuspend");
   return t;

fail:
   dylib_close(t->lib);
   free(t);
   return NULL;
}

static const xss_t *xss_get(void)
{
   xss_t *t;
#ifdef RETRO_ATOMIC_HAS_PTR
   if ((t = (xss_t*)retro_atomic_load_acquire_ptr(&xss_published)))
      return t;
   if (!(t = xss_load()))
      return NULL;
   if (!retro_atomic_cas_ptr(&xss_published, NULL, t))
   {
      dylib_close(t->lib);
      free(t);
      return (const xss_t*)retro_atomic_load_acquire_ptr(&xss_published);
   }
   return t;
#else
   if (!xss_published)
      xss_published = xss_load();
   return xss_published;
#endif
}

static bool xss_screensaver_inhibit(Display *dpy, bool enable)
{
    const xss_t *xss;
    int dummy, min, maj;
    /* Guard against being called with a NULL Display.  This
     * happens with the SDL2 video driver under HAVE_X11 +
     * HAVE_XSCRNSAVER builds without HAVE_DBUS: SDL2's
     * sdl2_set_handles() in gfx/common/sdl2_common.c sets the
     * display *type* to RARCH_DISPLAY_X11 (so the gate in
     * x11_suspend_screensaver passes) and routes the SDL-owned
     * X Display through video_driver_display_set(), but the
     * file-scope g_x11_dpy here stays at its initial NULL --
     * it's only assigned in the xvideo / GL / X11-direct init
     * paths.  libX11's XQueryExtension() then SEGVs at a tiny
     * offset off the NULL display pointer.  Surfaced by the
     * ASan+UBSan CI workflow's headless SDL2 smoke (b9777c8 +
     * d967813), where dbus-1 isn't apt-installed but libXss is. */
    if (!dpy || !(xss = xss_get()))
       return false;
    if (       !xss->query_extension(dpy, &dummy, &dummy)
            || !xss->query_version(dpy, &maj, &min)
            || (maj < 1)
            || (maj == 1 && min < 1))
            return false;
    xss->suspend(dpy, enable);
    XResetScreenSaver(dpy);
    return true;
}
#else
static bool xss_screensaver_inhibit(Display *dpy, bool enable) { return false; }
#endif

enum xdg_screensaver_de
{
   XDG_SCREENSAVER_DE_OTHER = 0,
   XDG_SCREENSAVER_DE_KDE,
   XDG_SCREENSAVER_DE_GNOME
};

/* The desktop xdg-screensaver will pick, read from the environment the
 * way it reads it: the first XDG_CURRENT_DESKTOP entry it knows, then
 * the classic session variables. Anything it would settle by asking a
 * session bus, or an override, reads as OTHER. */
static enum xdg_screensaver_de xdg_screensaver_desktop(void)
{
   static const struct
   {
      const char *name;
      enum xdg_screensaver_de de;
   } known[] =
   {
      { "KDE",           XDG_SCREENSAVER_DE_KDE   },
      { "GNOME",         XDG_SCREENSAVER_DE_GNOME },
      { "Cinnamon",      XDG_SCREENSAVER_DE_OTHER },
      { "X-Cinnamon",    XDG_SCREENSAVER_DE_OTHER },
      { "ENLIGHTENMENT", XDG_SCREENSAVER_DE_OTHER },
      { "DEEPIN",        XDG_SCREENSAVER_DE_OTHER },
      { "Deepin",        XDG_SCREENSAVER_DE_OTHER },
      { "deepin",        XDG_SCREENSAVER_DE_OTHER },
      { "DDE",           XDG_SCREENSAVER_DE_OTHER },
      { "LXDE",          XDG_SCREENSAVER_DE_OTHER },
      { "LXQt",          XDG_SCREENSAVER_DE_OTHER },
      { "MATE",          XDG_SCREENSAVER_DE_OTHER },
      { "XFCE",          XDG_SCREENSAVER_DE_OTHER },
      { "Budgie",        XDG_SCREENSAVER_DE_OTHER },
      { "X-Generic",     XDG_SCREENSAVER_DE_OTHER }
   };
   const char *env;
   const char *cur;

   if (     ((env = getenv("XDG_UTILS_OVERRIDE_DE")) && *env)
         || ((env = getenv("XDG_UTILS_SCREENSAVER_OVERRIDE_DE")) && *env)
         || access("/run/.toolboxenv", F_OK) == 0)
      return XDG_SCREENSAVER_DE_OTHER;

   if ((cur = getenv("XDG_CURRENT_DESKTOP")))
   {
      while (*cur)
      {
         size_t i;
         size_t _len = strcspn(cur, ":");
         for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
            if (     strlen(known[i].name) == _len
                  && !strncmp(cur, known[i].name, _len))
               return known[i].de;
         cur += _len;
         if (*cur == ':')
            cur++;
      }
   }

   if ((env = getenv("KDE_FULL_SESSION")) && *env)
      return XDG_SCREENSAVER_DE_KDE;
   if ((env = getenv("GNOME_DESKTOP_SESSION_ID")) && *env)
      return XDG_SCREENSAVER_DE_GNOME;
   return XDG_SCREENSAVER_DE_OTHER;
}

/* Probe once for xdg-screensaver and its xset backend dependency.
 * xdg-screensaver's "X11" backend shells out to xset; if xset is missing
 * (common on minimal installs / containers / some WMs without
 * x11-xserver-utils), invoking xdg-screensaver spams stderr with
 * "xset: not found" and "Illegal number" without us ever knowing why.
 * Check up front so we can silently no-op instead. */
static bool xdg_screensaver_probe(void)
{
   const char *env;
   int ret;
   /* Both are needed: xdg-screensaver itself, and xset which it execs.
    * `command -v` is a POSIX shell builtin so this works under /bin/sh
    * on every platform that has system(). Redirecting both streams
    * keeps the probe silent. */
   ret = system("command -v xdg-screensaver >/dev/null 2>&1 && "
                "command -v xset >/dev/null 2>&1");
   if (ret == -1 || WEXITSTATUS(ret) != 0)
   {
      RARCH_LOG("[X11] xdg-screensaver or xset not available; screensaver suspension disabled.\n");
      return false;
   }

   /* On KDE 4 and later and on GNOME 3, "suspend" hands the inhibit to
    * a Perl helper that talks D-Bus through Net::DBus and X11::Protocol.
    * It runs detached, so a missing module fails it on stderr while
    * xdg-screensaver itself still exits 0. */
   switch (xdg_screensaver_desktop())
   {
      case XDG_SCREENSAVER_DE_KDE:
         if (!(env = getenv("KDE_SESSION_VERSION")) || !*env)
            return true;
         ret = system("perl -MNet::DBus -MX11::Protocol -e 1 "
                      ">/dev/null 2>&1");
         break;
      case XDG_SCREENSAVER_DE_GNOME:
         /* GNOME 2 is told apart by this tool and has its own backend. */
         ret = system("command -v gnome-default-applications-properties "
                      ">/dev/null 2>&1 || "
                      "perl -MNet::DBus -MX11::Protocol -e 1 "
                      ">/dev/null 2>&1");
         break;
      default:
         return true;
   }
   if (ret == -1 || WEXITSTATUS(ret) != 0)
   {
      RARCH_LOG("[X11] xdg-screensaver needs Perl's Net::DBus and X11::Protocol on this desktop; screensaver suspension disabled.\n");
      return false;
   }
   return true;
}

static void xdg_screensaver_inhibit(Window wnd)
{
   int  ret;
   size_t _len;
   char cmd[64];

   RARCH_LOG("[X11] Suspending screensaver (X11, xdg-screensaver).\n");

   if (g_x11_dpy && g_x11_win)
   {
      /* Make sure the window has a title, even if it's a bogus one, otherwise
       * xdg-screensaver will fail and report to stderr, framing RA for its bug.
       * The title already applied is written again; before there is one, a
       * single space character keeps the title bar visibly the same, as if
       * there's no title at all. */
      size_t title_len;
      const char *title = video_driver_lend_window_title(&title_len, true);
      if (!title)
      {
         title     = " ";
         title_len = 1;
      }
      XChangeProperty(g_x11_dpy, g_x11_win, XA_WM_NAME, XA_STRING,
            8, PropModeReplace, (const unsigned char*) title, (int)title_len);

#ifdef X_HAVE_UTF8_STRING
      /* Also set the EWMH _NET_WM_NAME (UTF8_STRING). Without this, a
       * title containing non-Latin-1 characters set via the legacy
       * WM_NAME above is rendered garbled by EWMH-aware window managers,
       * and this code path (which runs on screensaver inhibit, i.e. on
       * window creation and game open/close transitions) would otherwise
       * leave a stale legacy-only title behind. Purely additive: if the
       * atoms are unavailable, WM_NAME remains the sole fallback. */
      {
         Atom XA_NET_WM_NAME      = XInternAtom(g_x11_dpy, "_NET_WM_NAME",      False);
         Atom XA_NET_WM_ICON_NAME = XInternAtom(g_x11_dpy, "_NET_WM_ICON_NAME", False);
         Atom XA_UTF8_STRING      = XInternAtom(g_x11_dpy, "UTF8_STRING",       False);

         if (XA_UTF8_STRING)
         {
            if (XA_NET_WM_NAME)
               XChangeProperty(g_x11_dpy, g_x11_win, XA_NET_WM_NAME,
                     XA_UTF8_STRING, 8, PropModeReplace,
                     (const unsigned char*)title, (int)title_len);
            if (XA_NET_WM_ICON_NAME)
               XChangeProperty(g_x11_dpy, g_x11_win, XA_NET_WM_ICON_NAME,
                     XA_UTF8_STRING, 8, PropModeReplace,
                     (const unsigned char*)title, (int)title_len);
         }
      }
#endif
   }

   _len = strlcpy_lit(cmd, "xdg-screensaver suspend 0x", sizeof(cmd));
   snprintf(cmd + _len, sizeof(cmd) - _len, "%x", (int)wnd);

   if ((ret = system(cmd)) == -1)
   {
      xdg_screensaver_available = false;
      RARCH_WARN("[X11] Failed to launch xdg-screensaver.\n");
   }
   else if (WEXITSTATUS(ret))
   {
      xdg_screensaver_available = false;
      RARCH_WARN("[X11] Could not suspend screensaver.\n");
   }
}

/* xdg-screensaver, the last resort: its suspend lasts as long as the
 * window, so it is only started when nothing else holds the
 * screensaver. */
static void x11_xdg_screensaver_fallback(Window wnd)
{
   static bool probed = false;
   if (!xdg_screensaver_available)
      return;
   if (!probed)
   {
      xdg_screensaver_available = xdg_screensaver_probe();
      probed = true;
   }
   if (xdg_screensaver_available)
      xdg_screensaver_inhibit(wnd);
}

#ifdef RARCH_HAVE_DBUS_SCREENSAVER
/* Set while the D-Bus worker has not yet said whether it inhibited the
 * screensaver and nothing else holds it; x11_check_window() then starts
 * the xdg-screensaver fallback once D-Bus is known to have failed. */
static bool g_x11_xdg_deferred = false;
#endif

bool x11_suspend_screensaver(void *data, bool enable)
{
   Window wnd;
#ifdef RARCH_HAVE_DBUS_SCREENSAVER
   bool dbus_asked = false;
#endif
   if (video_driver_display_type_get() != RARCH_DISPLAY_X11)
      return false;
   wnd = video_driver_window_get();
#ifdef RARCH_HAVE_DBUS_SCREENSAVER
   /* D-Bus answers on its own worker; XScreenSaver is a request on this
    * thread's display, so it is asked alongside rather than after. */
   dbus_asked         = dbus_suspend_screensaver(enable);
   g_x11_xdg_deferred = false;
#endif
   if (!xss_screensaver_inhibit(g_x11_dpy, enable) && enable)
   {
#ifdef RARCH_HAVE_DBUS_SCREENSAVER
      if (dbus_asked)
      {
         if (dbus_screensaver_state() == DBUS_SCREENSAVER_FAILED)
            x11_xdg_screensaver_fallback(wnd);
         else if (dbus_screensaver_state() == DBUS_SCREENSAVER_PENDING)
            g_x11_xdg_deferred = true;
         return true;
      }
#endif
      x11_xdg_screensaver_fallback(wnd);
   }
   return true;
}

#ifdef HAVE_XF86VM
float x11_get_refresh_rate(void *data)
{
   XWindowAttributes attr;
   XF86VidModeModeLine modeline;
   Screen *screen;
   int screenid;
   int dotclock;

   if (!g_x11_dpy || g_x11_win == None)
      return 0.0f;

   if (!XGetWindowAttributes(g_x11_dpy, g_x11_win, &attr))
      return 0.0f;

   screen = attr.screen;
   screenid = XScreenNumberOfScreen(screen);

   /* A server without the extension (Xvfb, some nested and remote
    * servers) leaves the modeline unset, and a zero total made this
    * a NaN or an infinity that the callers then paced by. Unknown is
    * 0, as the other paths here report it. */
   dotclock = 0;
   memset(&modeline, 0, sizeof(modeline));
   if (!XF86VidModeGetModeLine(g_x11_dpy, screenid, &dotclock, &modeline)
         || !modeline.htotal || !modeline.vtotal || !dotclock)
      return 0.0f;

   /* non-native modes like 1080p on a 4K display might use DoubleScan */
   if (modeline.flags & V_DBLSCAN)
      dotclock /= 2;

   return (float)dotclock * 1000.0f / modeline.htotal / modeline.vtotal;
}

static bool get_video_mode(
      Display *dpy, unsigned width, unsigned height,
      XF86VidModeModeInfo *mode, XF86VidModeModeInfo *x11_desktop_mode)
{
   int i, num_modes                = 0;
   bool ret                        = false;
   float refresh_mod               = 0.0f;
   float minimum_fps_diff          = 0.0f;
   XF86VidModeModeInfo **modes     = NULL;
   settings_t *settings            = config_get_ptr();
   unsigned black_frame_insertion  = settings->uints.video_black_frame_insertion;
   float video_refresh_rate        = settings->floats.video_refresh_rate;

   XF86VidModeGetAllModeLines(dpy, DefaultScreen(dpy), &num_modes, &modes);

   if (!num_modes)
   {
      XFree(modes);
      return false;
   }

   *x11_desktop_mode = *modes[0];

   /* If we use black frame insertion, we fake a 60 Hz monitor
    * for 120 Hz one, etc, so try to match that. */
   refresh_mod = 1.0f / (black_frame_insertion + 1.0f);

   for (i = 0; i < num_modes; i++)
   {
      float refresh, diff;
      const XF86VidModeModeInfo *m = modes[i];

      if (!m)
         continue;

      if (m->hdisplay != width)
         continue;
      if (m->vdisplay != height)
         continue;

      refresh = refresh_mod * m->dotclock * 1000.0f / (m->htotal * m->vtotal);
      diff    = fabsf(refresh - video_refresh_rate);

      if (!ret || diff < minimum_fps_diff)
      {
         *mode = *m;
         minimum_fps_diff = diff;
      }
      ret = true;
   }

   XFree(modes);
   return ret;
}

bool x11_enter_fullscreen(
      Display *dpy, unsigned width,
      unsigned height)
{
   XF86VidModeModeInfo mode;

   if (!get_video_mode(dpy, width, height, &mode, &desktop_mode))
      return false;

   if (!XF86VidModeSwitchToMode(dpy, DefaultScreen(dpy), &mode))
      return false;

   XF86VidModeSetViewPort(dpy, DefaultScreen(dpy), 0, 0);
   return true;
}

void x11_exit_fullscreen(Display *dpy)
{
   XF86VidModeSwitchToMode(dpy, DefaultScreen(dpy), &desktop_mode);
   XF86VidModeSetViewPort(dpy, DefaultScreen(dpy), 0, 0);
}
#endif

static void x11_init_keyboard_lut(void)
{
   const struct rarch_key_map *map       = rarch_key_map_x11;
   const struct rarch_key_map *map_start = rarch_key_map_x11;

   memset(x11_keysym_lut, 0, sizeof(x11_keysym_lut));
   x11_keysym_rlut_size = 0;

   for (; map->rk != RETROK_UNKNOWN; map++)
   {
      x11_keysym_lut[map->rk] = (enum retro_key)map->sym;
      if (map->sym > x11_keysym_rlut_size)
         x11_keysym_rlut_size = map->sym;
   }

   if (x11_keysym_rlut_size < 65536)
   {
      if (x11_keysym_rlut)
         free(x11_keysym_rlut);

      /* NULL-check the calloc: the populate loop below dereferences
       * x11_keysym_rlut[map->sym] unconditionally, so an OOM here
       * would segfault.  The reader (x11_keysym_lookup, line ~493)
       * guards with 'if (x11_keysym_rlut && sym < size)', so leaving
       * the pointer NULL on failure cleanly disables the rlut path
       * without further damage. */
      if (!(x11_keysym_rlut = (unsigned*)calloc(++x11_keysym_rlut_size, sizeof(unsigned))))
         x11_keysym_rlut_size = 0;
      else
         for (map = map_start; map->rk != RETROK_UNKNOWN; map++)
            x11_keysym_rlut[map->sym] = (enum retro_key)map->rk;
   }
   else
      x11_keysym_rlut_size = 0;
}

static void x11_destroy_input_context(XIM *xim, XIC *xic)
{
   if (*xic)
   {
      XDestroyIC(*xic);
      *xic = NULL;
   }

   if (*xim)
   {
      XCloseIM(*xim);
      *xim = NULL;
   }

   memset(x11_keysym_lut, 0, sizeof(x11_keysym_lut));
   if (x11_keysym_rlut)
   {
      free(x11_keysym_rlut);
      x11_keysym_rlut = NULL;
   }
   x11_keysym_rlut_size = 0;
}


static bool x11_create_input_context(Display *dpy,
      Window win, XIM *xim, XIC *xic)
{
   x11_destroy_input_context(xim, xic);
   x11_init_keyboard_lut();

   g_x11_mapped = true;

   if (!(*xim = XOpenIM(dpy, NULL, NULL, NULL)))
   {
      RARCH_ERR("[X11] Failed to open input method.\n");
      return false;
   }

   if (!(*xic = XCreateIC(*xim, XNInputStyle,
         XIMPreeditNothing | XIMStatusNothing, XNClientWindow, win, NULL)))
   {
      RARCH_ERR("[X11] Failed to create input context.\n");
      return false;
   }

   XSetICFocus(*xic);
   return true;
}


static enum retro_key x11_translate_keysym_to_rk(unsigned sym)
{
   size_t i;

   /* Fast path */
   if (x11_keysym_rlut && sym < x11_keysym_rlut_size)
      return (enum retro_key)x11_keysym_rlut[sym];

   /* Slow path */
   for (i = 0; i < ARRAY_SIZE(x11_keysym_lut); i++)
   {
      if (x11_keysym_lut[i] != sym)
         continue;

      return (enum retro_key)i;
   }

   return RETROK_UNKNOWN;
}

static void x11_handle_key_event(unsigned keycode, XEvent *event,
      XIC ic, bool filter)
{
   int i;
   Status status;
   uint32_t chars[32];
   unsigned key   = 0;
   uint16_t mod   = 0;
   unsigned state = event->xkey.state;
   bool down      = event->type == KeyPress;
   int num        = 0;
   KeySym keysym  = 0;

   chars[0]       = '\0';

   /* this code generates the localized chars using keysyms */
   if (!filter)
   {
      if (down)
      {
         char keybuf[32];

         keybuf[0] = '\0';
#ifdef X_HAVE_UTF8_STRING
         status = 0;
         /* XwcLookupString doesn't seem to work. */
         num = Xutf8LookupString(ic, &event->xkey, keybuf,
               ARRAY_SIZE(keybuf), &keysym, &status);
         /* libc functions need UTF-8 locale to work properly,
          * which makes mbrtowc a bit impractical.
          *
          * Use custom UTF8 -> UTF-32 conversion. */
         num = (int)utf8_conv_utf32(chars, ARRAY_SIZE(chars), keybuf, num);
#else
         num = XLookupString(&event->xkey, keybuf,
               sizeof(keybuf), &keysym, NULL); /* ASCII only. */
         for (i = 0; i < num; i++)
            chars[i] = keybuf[i] & 0x7f;
#endif
      }
      else
         keysym = XLookupKeysym(&event->xkey,
               (state & ShiftMask) || (state & LockMask));
   }

   /* We can't feed uppercase letters to the keycode translator.
    * Seems like a bad idea to feed it keysyms anyway, so here
    * is a little hack...
    **/
   if (keysym >= XK_A && keysym <= XK_Z)
       keysym += XK_z - XK_Z;

   /* Get the real keycode, that correctly ignores international layouts
    * as windows code does. */
   key     = x11_translate_keysym_to_rk(keycode);

   if (state & ShiftMask)
      mod |= RETROKMOD_SHIFT;
   if (state & LockMask)
      mod |= RETROKMOD_CAPSLOCK;
   if (state & ControlMask)
      mod |= RETROKMOD_CTRL;
   if (state & Mod1Mask)
      mod |= RETROKMOD_ALT;
   if (state & Mod2Mask)
      mod |= RETROKMOD_NUMLOCK;
   if (state & Mod3Mask)
      mod |= RETROKMOD_SCROLLOCK;
   if (state & Mod4Mask)
      mod |= RETROKMOD_META;

   input_keyboard_event(down, key, chars[0], mod, RETRO_DEVICE_KEYBOARD);

   for (i = 1; i < num; i++)
      input_keyboard_event(down, RETROK_UNKNOWN,
            chars[i], mod, RETRO_DEVICE_KEYBOARD);
}

#ifdef HAVE_MENU
static void x11_dnd_send(Atom type, long l1, long l2, long l4)
{
   XEvent xev                 = {0};
   xev.xclient.type           = ClientMessage;
   xev.xclient.display        = g_x11_dpy;
   xev.xclient.window         = g_x11_dnd_source;
   xev.xclient.message_type   = type;
   xev.xclient.format         = 32;
   xev.xclient.data.l[0]      = (long)g_x11_win;
   xev.xclient.data.l[1]      = l1;
   xev.xclient.data.l[2]      = l2;
   xev.xclient.data.l[4]      = l4;
   XSendEvent(g_x11_dpy, g_x11_dnd_source, False, NoEventMask, &xev);
}

static Atom x11_dnd_choose_target(const Atom *types, unsigned long count)
{
   unsigned first = menu_driver_accepts_drop_text() ? X11_DND_UTF8 : X11_DND_PNG;
   unsigned i;
   for (i = first; i < X11_DND_ATOM_LAST; i++)
   {
      unsigned long j;
      for (j = 0; j < count; j++)
         if (types[j] == g_x11_dnd_atoms[i])
            return types[j];
   }
   return None;
}

static Atom x11_dnd_offered_target(const XClientMessageEvent *m)
{
   Atom type, target = None;
   int format;
   unsigned long n, after;
   unsigned char *data = NULL;
   if (!(m->data.l[1] & 1))
   {
      Atom types[3];
      types[0] = (Atom)m->data.l[2];
      types[1] = (Atom)m->data.l[3];
      types[2] = (Atom)m->data.l[4];
      return x11_dnd_choose_target(types, 3);
   }
   if (XGetWindowProperty(g_x11_dpy, (Window)m->data.l[0],
            g_x11_dnd_atoms[X11_DND_TYPE_LIST], 0, 1024, False,
            XA_ATOM, &type, &format, &n, &after, &data) == Success
         && data && format == 32 && type == XA_ATOM)
      target = x11_dnd_choose_target((Atom*)data, n);
   if (data)
      XFree(data);
   return target;
}

static void x11_dnd_client_message(const XClientMessageEvent *m)
{
   const Atom *a = g_x11_dnd_atoms;

   if (m->message_type == a[X11_DND_ENTER])
   {
      g_x11_dnd_source = (Window)m->data.l[0];
      g_x11_dnd_x = g_x11_dnd_y = -1;
      g_x11_dnd_target = x11_dnd_offered_target(m);
   }
   else if ((Window)m->data.l[0] != g_x11_dnd_source)
      return;
   else if (m->message_type == a[X11_DND_POSITION])
   {
      Window child;
      if (!XTranslateCoordinates(g_x11_dpy, DefaultRootWindow(g_x11_dpy),
               g_x11_win, (int16_t)(m->data.l[2] >> 16),
               (int16_t)m->data.l[2], &g_x11_dnd_x, &g_x11_dnd_y, &child))
         g_x11_dnd_x = g_x11_dnd_y = -1;
      x11_dnd_send(a[X11_DND_STATUS], g_x11_dnd_target ? 3 : 0, 0,
            g_x11_dnd_target ? (long)a[X11_DND_ACTION_COPY] : None);
   }
   else if (m->message_type == a[X11_DND_LEAVE])
      g_x11_dnd_source = None;
   else if (m->message_type == a[X11_DND_DROP])
   {
      if (g_x11_dnd_target)
         XConvertSelection(g_x11_dpy, a[X11_DND_SELECTION],
               g_x11_dnd_target, a[X11_DND_SELECTION], g_x11_win,
               (Time)m->data.l[2]);
      else
      {
         x11_dnd_send(a[X11_DND_FINISHED], 0, None, 0);
         g_x11_dnd_source = None;
      }
   }
}

static void x11_drop_free(void *data)
{
   XFree(data);
}

static void x11_dnd_selection(const XSelectionEvent *s)
{
   bool dropped = false;

   if (s->property != None)
   {
      Atom type;
      int format;
      unsigned long n, after;
      unsigned char *data = NULL;

      bool image = g_x11_dnd_target == g_x11_dnd_atoms[X11_DND_PNG]
         || g_x11_dnd_target == g_x11_dnd_atoms[X11_DND_JPEG]
         || g_x11_dnd_target == g_x11_dnd_atoms[X11_DND_WEBP]
         || g_x11_dnd_target == g_x11_dnd_atoms[X11_DND_GIF];
      /* Keep the initial INCR property until the chunk reader is ready. */
      if (     XGetWindowProperty(g_x11_dpy, g_x11_win, s->property,
                  0, image ? 16 * 1024 * 1024 : 65536, False, AnyPropertyType,
                  &type, &format, &n, &after, &data) == Success)
      {
         if (image && type == XInternAtom(g_x11_dpy, "INCR", False))
         {
            XWindowAttributes attr;
            if (XGetWindowAttributes(g_x11_dpy, g_x11_win, &attr))
            {
               size_t size;
               unsigned char *bytes;
               XSelectInput(g_x11_dpy, g_x11_win, attr.your_event_mask | PropertyChangeMask);
               bytes = x11_clipboard_chunks(g_x11_win, s->property,
                     g_x11_dnd_target, &size);
               XSelectInput(g_x11_dpy, g_x11_win, attr.your_event_mask);
               if (bytes)
                  dropped = menu_driver_drop_take((char*)bytes, size, false,
                        g_x11_dnd_x, g_x11_dnd_y, free);
            }
         }
         else if (data && format == 8 && !after && type == g_x11_dnd_target)
         {
            if (type == g_x11_dnd_atoms[X11_DND_URI_LIST])
               dropped = menu_driver_drop_uri_list((char*)data, g_x11_dnd_x, g_x11_dnd_y);
            else
            {
               dropped = menu_driver_drop_take((char*)data, n, !image,
                     g_x11_dnd_x, g_x11_dnd_y, x11_drop_free);
               data = NULL;
            }
         }
         XDeleteProperty(g_x11_dpy, g_x11_win, s->property);
      }
      if (data)
         XFree(data);
   }

   if (g_x11_dnd_source != None)
      x11_dnd_send(g_x11_dnd_atoms[X11_DND_FINISHED], dropped ? 1 : 0,
            dropped ? (long)g_x11_dnd_atoms[X11_DND_ACTION_COPY] : None, 0);
   g_x11_dnd_source = None;
}
#endif

#ifdef HAVE_VIDEO_WINDOWS
#define X11_VIDEO_WINDOW_RETIRED     8

/* What x11_video_window_error() tells a secondary window's errors by:
 * the serials of the requests that made it and its resources, and its
 * generation, 0 while unused. Written on the context thread, read on
 * whichever thread reads an error off g_x11_dpy. Entries by screen,
 * then the last few windows destroyed, whose errors can still be on
 * their way. */
typedef struct
{
   retro_atomic_size_t first;
   retro_atomic_size_t last;
   retro_atomic_int_t  id[2];
   retro_atomic_int_t  generation;
} x11_video_window_ids_t;

static x11_video_window_t *x11_video_windows[RETRO_VIDEO_VIEWS_MAX];
static unsigned x11_video_window_count;
static x11_video_window_ids_t x11_video_window_ids[
      RETRO_VIDEO_VIEWS_MAX + X11_VIDEO_WINDOW_RETIRED];
static unsigned x11_video_window_retired;
/* By screen, the generation of a window that drew an error, for the
 * context thread */
static retro_atomic_int_t x11_video_window_failed[RETRO_VIDEO_VIEWS_MAX];
/* A bit by screen for each open window with the keyboard focus, for
 * x11_has_focus() */
static retro_atomic_int_t x11_video_windows_focus;
/* The handler x11_video_window_error() replaced, as a size_t */
static retro_atomic_size_t x11_video_window_chain;
/* Set while the error goes down the chain: a handler set for the
 * length of a request that chains back to this one ends there */
static retro_atomic_int_t  x11_video_window_chaining;
/* The user's last key or button press on a window of ours */
static Time x11_user_time;

static bool x11_check_atom_supported(Display *dpy, Atom atom);
static void x11_video_window_release(x11_video_window_t *state);

/* Xlib's default handler exits on any error, so an error in a window
 * made here - one destroyed by another client, say - fails that window
 * instead. Anything else goes to the handler this one replaced. */
static int x11_video_window_error(Display *dpy, XErrorEvent *event)
{
   unsigned i;
   XErrorHandler chain;
   if (dpy == g_x11_dpy)
   {
      for (i = 1; i < ARRAY_SIZE(x11_video_window_ids); i++)
      {
         x11_video_window_ids_t *ids = &x11_video_window_ids[i];
         int generation = retro_atomic_load_acquire_int(&ids->generation);
         size_t first   = retro_atomic_load_acquire_size(&ids->first);
         XID id0        = (XID)(unsigned)retro_atomic_load_acquire_int(&ids->id[0]);
         XID id1        = (XID)(unsigned)retro_atomic_load_acquire_int(&ids->id[1]);
         if (     (first
                  && event->serial >= first
                  && event->serial <= retro_atomic_load_acquire_size(&ids->last))
               || (event->resourceid
                  && (event->resourceid == id0 || event->resourceid == id1)))
         {
            /* Only for the window the ids were read for: one that has
             * replaced it meanwhile has another generation */
            if (     i < RETRO_VIDEO_VIEWS_MAX && generation
                  && generation == retro_atomic_load_acquire_int(&ids->generation))
               retro_atomic_store_release_int(&x11_video_window_failed[i],
                     generation);
            return 0;
         }
      }
   }
   /* The input driver's own connection selecting keys on a window that
    * has just gone */
   else if (event->error_code == BadWindow && event->resourceid)
   {
      for (i = 1; i < ARRAY_SIZE(x11_video_window_ids); i++)
         if (event->resourceid == (XID)(unsigned)
               retro_atomic_load_acquire_int(&x11_video_window_ids[i].id[0]))
            return 0;
   }
   if (     (chain = (XErrorHandler)retro_atomic_load_acquire_size(
               &x11_video_window_chain))
         && retro_atomic_cas_int(&x11_video_window_chaining, 0, 1))
   {
      int ret = chain(dpy, event);
      retro_atomic_store_release_int(&x11_video_window_chaining, 0);
      return ret;
   }
   return 0;
}

/* Done when g_x11_dpy opens, before any request on it can fail, and
 * again on every create, as a save and restore elsewhere may have put
 * back the handler this one replaced. */
static void x11_video_window_error_install(void)
{
   XErrorHandler prev = XSetErrorHandler(x11_video_window_error);
   if (prev != x11_video_window_error)
      retro_atomic_store_release_size(&x11_video_window_chain, (size_t)prev);
}

static video_window_common_t *x11_video_window_at(unsigned screen)
{
   return x11_video_windows[screen]
      ? &x11_video_windows[screen]->common : NULL;
}

#ifdef HAVE_XCB
/* Inside a window manager's frame the server reports the frame's
 * coordinates, and a manager need not follow a resize with a synthetic
 * event that has the root's. So the root position is asked for, and
 * the answer taken once it has come rather than waited for; one
 * question at a time, asked again if the window moved meanwhile. */
static void x11_video_window_translate(x11_video_window_t *state,
      retro_time_t at)
{
   xcb_connection_t *conn;
   state->translate_at = at;
   if (state->translate)
   {
      state->translate_again = true;
      return;
   }
   conn             = XGetXCBConnection(g_x11_dpy);
   state->translate = xcb_translate_coordinates(conn,
         (xcb_window_t)state->handle,
         (xcb_window_t)DefaultRootWindow(g_x11_dpy), 0, 0).sequence;
   xcb_flush(conn);
}

/* Drops the _NET_WM_STATE read that bounds wait for */
static void x11_video_window_unjudge(x11_video_window_t *state)
{
   if (state->judge_read)
      xcb_discard_reply(XGetXCBConnection(g_x11_dpy), state->judge_read);
   state->judge_read = 0;
}

/* Not fullscreen, maximised or minimised, by a _NET_WM_STATE reply */
static bool x11_video_window_normal(xcb_get_property_reply_t *reply)
{
   unsigned j, k;
   unsigned count          = 0;
   const xcb_atom_t *atoms = NULL;
   if (reply->format == 32 && reply->type == XCB_ATOM_ATOM)
   {
      atoms = (const xcb_atom_t*)xcb_get_property_value(reply);
      count = (unsigned)xcb_get_property_value_length(reply)
         / sizeof(*atoms);
   }
   for (j = 0; j < count; j++)
      for (k = 1; k < ARRAY_SIZE(x11_video_window_states); k++)
         if (atoms[j] == (xcb_atom_t)x11_video_window_states[k])
            return false;
   return true;
}

/* The bounds it is at, for GEOMETRY to save where the user left them,
 * as of 'at', when the event that told of them was taken. Before it is
 * mapped nothing is the user's. */
static void x11_video_window_moved(x11_video_window_t *state,
      retro_time_t at)
{
   if (!state->common.native->presentable)
      video_window_unsettled(&state->common, at);
   state->judge_at    = at;
   state->judge_pos   = state->common.pos;
   state->judge_dims  = state->common.native->dims;
   state->judge_state = state->wm_state;
   state->judge       = true;
   x11_video_window_unjudge(state);
}

/* A manager may set _NET_WM_STATE just after it configures, so bounds
 * wait one poll() for a change that came with them, and for the state
 * read out when they came, if any; not for one asked since, so a later
 * change cannot hold them. Its PropertyNotify can come pumps later, so
 * they also wait for a read that poll() asks for. */
static void x11_video_windows_judge(void)
{
   unsigned i;
   xcb_connection_t *conn = XGetXCBConnection(g_x11_dpy);
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      xcb_get_property_reply_t *reply = NULL;
      xcb_generic_error_t *error      = NULL;
      x11_video_window_t *state       = x11_video_windows[i];
      if (!state || !state->judge)
         continue;
      if (!state->judge_read)
      {
         if (state->wm_state && state->wm_state == state->judge_state)
            continue;
         state->judge_normal = state->wm_normal
            && !state->common.request.settings.fullscreen;
         if (state->judge_normal && x11_video_window_states[0])
         {
            state->judge_read = xcb_get_property(conn, 0,
                  (xcb_window_t)state->handle,
                  (xcb_atom_t)x11_video_window_states[0], XCB_ATOM_ATOM,
                  0, 32).sequence;
            xcb_flush(conn);
            continue;
         }
      }
      else if (!xcb_poll_for_reply(conn, state->judge_read,
               (void**)&reply, &error))
         continue;
      else
      {
         state->judge_read = 0;
         if (!reply || !x11_video_window_normal(reply))
            state->judge_normal = false;
         free(reply);
         free(error);
      }
      state->judge = false;
      video_window_moved(&state->common, state->judge_pos, true,
            state->judge_dims, state->judge_normal, state->judge_at);
   }
}

/* _NET_WM_STATE changed: read again, taken once it has come, as the
 * root position is */
static void x11_video_window_read_state(x11_video_window_t *state)
{
   xcb_connection_t *conn;
   if (state->wm_state)
   {
      state->wm_state_again = true;
      return;
   }
   conn            = XGetXCBConnection(g_x11_dpy);
   state->wm_state = xcb_get_property(conn, 0,
         (xcb_window_t)state->handle,
         (xcb_atom_t)x11_video_window_states[0], XCB_ATOM_ATOM, 0,
         32).sequence;
   xcb_flush(conn);
}

static void x11_video_windows_states(void)
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      xcb_get_property_reply_t *reply = NULL;
      xcb_generic_error_t *error      = NULL;
      x11_video_window_t *state       = x11_video_windows[i];
      if (     !state || !state->wm_state
            || !xcb_poll_for_reply(XGetXCBConnection(g_x11_dpy),
               state->wm_state, (void**)&reply, &error))
         continue;
      state->wm_state = 0;
      if (reply)
         state->wm_normal = x11_video_window_normal(reply);
      free(reply);
      free(error);
      if (state->wm_state_again)
      {
         state->wm_state_again = false;
         x11_video_window_read_state(state);
      }
   }
}

static void x11_video_windows_translated(void)
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      xcb_translate_coordinates_reply_t *reply = NULL;
      xcb_generic_error_t *error               = NULL;
      x11_video_window_t *state                = x11_video_windows[i];
      if (     !state || !state->translate
            || !xcb_poll_for_reply(XGetXCBConnection(g_x11_dpy),
               state->translate, (void**)&reply, &error))
         continue;
      state->translate = 0;
      if (reply && !state->common.closed)
      {
         unsigned pos = VIDEO_POS_PACK(reply->dst_x, reply->dst_y);
         if (pos != state->common.pos)
         {
            state->common.pos      = pos;
            state->common.pending |= VIDEO_WINDOW_EVENT_BIT(GEOMETRY);
         }
         /* One asked again has the size this position goes with */
         if (!state->translate_again)
            x11_video_window_moved(state, state->translate_at);
      }
      free(reply);
      free(error);
      if (state->translate_again)
      {
         state->translate_again = false;
         x11_video_window_translate(state, state->translate_at);
      }
   }
}
#endif

static void x11_video_windows_check_failed(void)
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      unsigned generation;
      x11_video_window_t *state = x11_video_windows[i];
      if (!retro_atomic_load_relaxed_int(&x11_video_window_failed[i]))
         continue;
      generation = (unsigned)retro_atomic_fetch_and_int(
            &x11_video_window_failed[i], 0);
      if (     state && !state->common.closed
            && state->common.request.generation == generation)
         video_window_mark_closed(&state->common);
   }
}

static void x11_video_windows_update_focus(void)
{
   unsigned i;
   int focus = 0;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (     x11_video_windows[i] && !x11_video_windows[i]->common.closed
            && x11_video_windows[i]->common.native->focused)
         focus |= 1 << i;
   retro_atomic_store_relaxed_int(&x11_video_windows_focus, focus);
}

/* An event of a secondary window goes to it; false for any other. A
 * window's events are told apart by its handle, so what is still
 * queued for a destroyed one cannot reach its replacement. Its keys
 * are handed back as the main window's, for the main window's path. */
static bool x11_video_window_event(XEvent *event)
{
   unsigned i;
   video_window_native_t *window;
   x11_video_window_t *state = NULL;

   if (!x11_video_window_count)
      return false;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (     x11_video_windows[i]
            && x11_video_windows[i]->handle == event->xany.window)
      {
         state = x11_video_windows[i];
         break;
      }
   }
   if (!state)
      return false;

   window = state->common.native;
   if (event->type == DestroyNotify)
      state->destroyed = true;
   if (state->common.closed)
      return true;

   switch (event->type)
   {
      case KeyPress:
      case KeyRelease:
         event->xkey.window = g_x11_win;
         return false;
      /* Unlike the main window's, this close does not quit */
      case ClientMessage:
         if ((Atom)event->xclient.data.l[0] == g_x11_quit_atom)
            video_window_mark_closed_by_user(&state->common);
         break;
      case DestroyNotify:
         video_window_mark_closed(&state->common);
         break;
      case ReparentNotify:
         state->reparented = event->xreparent.parent
            != DefaultRootWindow(g_x11_dpy);
#ifdef HAVE_XCB
         if (state->reparented)
            x11_video_window_translate(state,
                  cpu_features_get_time_usec());
#endif
         break;
      case ConfigureNotify:
         {
#ifdef HAVE_XCB
            retro_time_t at = cpu_features_get_time_usec();
#endif
            unsigned pos    = state->common.pos;
            unsigned dims   = VIDEO_SCALE_PACK(event->xconfigure.width,
                  event->xconfigure.height);
            if (!state->reparented)
               pos = VIDEO_POS_PACK(event->xconfigure.x,
                     event->xconfigure.y);
#ifdef HAVE_XCB
            else
               x11_video_window_translate(state, at);
#else
            /* The manager's synthetic event has root coordinates */
            else if (event->xconfigure.send_event)
               pos = VIDEO_POS_PACK(event->xconfigure.x,
                     event->xconfigure.y);
#endif
            if (dims != window->dims || pos != state->common.pos)
            {
               window->dims           = dims;
               state->common.pos      = pos;
               state->common.pending |= VIDEO_WINDOW_EVENT_BIT(GEOMETRY);
            }
#ifdef HAVE_XCB
            if (!state->reparented)
               x11_video_window_moved(state, at);
#endif
         }
         break;
#ifdef HAVE_XCB
      case PropertyNotify:
         if (     x11_video_window_states[0]
               && event->xproperty.atom == x11_video_window_states[0])
            x11_video_window_read_state(state);
         break;
#endif
      case MapNotify:
         video_window_unsettled(&state->common,
               cpu_features_get_time_usec());
         window->presentable    = true;
         state->common.pending &= ~VIDEO_WINDOW_EVENT_BIT(SUSPEND);
         state->common.pending |=  VIDEO_WINDOW_EVENT_BIT(RESUME);
         /* The server has made it, so another connection can select on it */
         retro_atomic_store_release_int(
               &g_x11_key_window_gens[state->common.request.screen],
               (int)window->generation);
         retro_atomic_store_release_int(
               &g_x11_key_windows[state->common.request.screen],
               (int)state->handle);
         /* Asked again once shown, as the main window does */
         if (state->common.request.settings.fullscreen)
            x11_set_net_wm_fullscreen(g_x11_dpy, state->handle);
         break;
      case UnmapNotify:
         window->presentable    = false;
         state->common.pending &= ~VIDEO_WINDOW_EVENT_BIT(RESUME);
         state->common.pending |=  VIDEO_WINDOW_EVENT_BIT(SUSPEND);
         break;
      case FocusIn:
         if (     event->xfocus.mode   != NotifyGrab
               && event->xfocus.mode   != NotifyUngrab
               && (   event->xfocus.detail == NotifyAncestor
                   || event->xfocus.detail == NotifyInferior
                   || event->xfocus.detail == NotifyNonlinear))
         {
            window->focused        = true;
            state->common.pending |= VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN);
         }
         break;
      case FocusOut:
         if (     event->xfocus.mode   != NotifyGrab
               && event->xfocus.mode   != NotifyUngrab
               && event->xfocus.detail != NotifyPointer)
         {
            window->focused        = false;
            state->common.pending &= ~VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN);
            state->common.pending |=  VIDEO_WINDOW_EVENT_BIT(FOCUS_LOSS);
         }
         break;
      default:
         break;
   }
   return true;
}

/* Bounds on the monitors there are now: on the preferred monitor, or
 * the one the saved bounds are mostly on, or else the main window's.
 * Saved bounds partly off that monitor are moved onto it; bounds that
 * are not on it at all, automatic ones and ones with no position set
 * are centred on it. */
static void x11_video_window_place(const video_window_settings_t *settings,
      int *x, int *y, unsigned *width, unsigned *height)
{
   video_window_rect_t rect, monitor;
   bool automatic             = !settings->dims || !settings->pos_set;
#ifdef RARCH_HAVE_X11_MONITORS
   unsigned i;
   int chosen                 = -1;
   const x11_monitors_t *snap = x11_monitors_get();
#endif

   rect.x    = VIDEO_POS_X(settings->pos);
   rect.y    = VIDEO_POS_Y(settings->pos);
   rect.w    = VIDEO_SCALE_W(settings->dims);
   rect.h    = VIDEO_SCALE_H(settings->dims);
   monitor.x = 0;
   monitor.y = 0;
   monitor.w = DisplayWidth(g_x11_dpy, DefaultScreen(g_x11_dpy));
   monitor.h = DisplayHeight(g_x11_dpy, DefaultScreen(g_x11_dpy));
   if (!settings->dims)
   {
      unsigned size = (unsigned)retro_atomic_load_relaxed_int(&g_x11_size);
      rect.w        = VIDEO_SCALE_W(size) ? VIDEO_SCALE_W(size) : 640;
      rect.h        = VIDEO_SCALE_H(size) ? VIDEO_SCALE_H(size) : 480;
   }

   /* The worker's monitors, never a round trip here; with none yet a
    * saved position cannot be checked, so it goes unused */
#ifdef RARCH_HAVE_X11_MONITORS
   if (snap)
   {
      unsigned best = 0;
      for (i = 0; i < snap->count && settings->monitor; i++)
         if (snap->mon[i].ordinal == settings->monitor)
            chosen = (int)i;
      for (i = 0; i < snap->count && !settings->monitor && !automatic; i++)
      {
         unsigned area;
         video_window_rect_t screen;
         screen.x = snap->mon[i].x;
         screen.y = snap->mon[i].y;
         screen.w = snap->mon[i].w;
         screen.h = snap->mon[i].h;
         if ((area = video_window_rect_overlap(&rect, &screen)) > best)
         {
            best   = area;
            chosen = (int)i;
         }
      }
      for (i = 0; i < snap->count && chosen < 0; i++)
         if (snap->mon[i].ordinal == g_x11_screen + 1)
            chosen = (int)i;
      if (chosen < 0 && snap->count > 0)
         chosen = 0;
      if (chosen >= 0)
      {
         monitor.x = snap->mon[chosen].x;
         monitor.y = snap->mon[chosen].y;
         monitor.w = snap->mon[chosen].w;
         monitor.h = snap->mon[chosen].h;
      }
   }
   else
      automatic = true;
   x11_monitors_put();
#else
   automatic = true;
#endif

   if (settings->fullscreen)
      rect = monitor;
   else
      video_window_place_rect(&rect, &monitor, automatic);
   *x      = rect.x;
   *y      = rect.y;
   *width  = (unsigned)rect.w;
   *height = (unsigned)rect.h;
}

static void x11_video_window_unfullscreen(Window win)
{
   XEvent xev                 = {0};
   xev.xclient.type           = ClientMessage;
   xev.xclient.send_event     = True;
   xev.xclient.message_type   = XInternAtom(g_x11_dpy, "_NET_WM_STATE", False);
   xev.xclient.window         = win;
   xev.xclient.format         = 32;
   xev.xclient.data.l[0]      = _NET_WM_STATE_REMOVE;
   xev.xclient.data.l[1]      = XInternAtom(g_x11_dpy,
         "_NET_WM_STATE_FULLSCREEN", False);
   XSendEvent(g_x11_dpy, DefaultRootWindow(g_x11_dpy), False,
         SubstructureRedirectMask | SubstructureNotifyMask, &xev);
}

bool x11_video_window_create(void *owner,
      const video_window_request_t *request,
      video_window_native_t *window, Visual *visual, int depth)
{
   XSizeHints hints;
   XSetWindowAttributes swa;
   char title[64];
   unsigned width, height;
   int x, y;
   x11_video_window_ids_t *ids;
   x11_video_window_t *state;
   Window root;

   if (     request && request->screen < RETRO_VIDEO_VIEWS_MAX
         && x11_video_windows[request->screen]
         && !x11_video_windows[request->screen]->common.owner)
      x11_video_window_release(x11_video_windows[request->screen]);
   if (     !owner || !request || !window || !visual || window->state
         || !g_x11_dpy || !g_x11_win || !g_x11_quit_atom
         || !request->generation
         || !request->screen
         || request->screen >= RETRO_VIDEO_VIEWS_MAX
         || request->settings.mode != VIDEO_WINDOW_SEPARATE
         || x11_video_windows[request->screen]
         || (request->settings.dims
            && (  !VIDEO_SCALE_W(request->settings.dims)
               || !VIDEO_SCALE_H(request->settings.dims))))
      return false;
   if (!(state = (x11_video_window_t*)calloc(1, sizeof(*state))))
      return false;

   x11_video_window_error_install();

   root = DefaultRootWindow(g_x11_dpy);
   x11_video_window_place(&request->settings, &x, &y, &width, &height);

   ids = &x11_video_window_ids[request->screen];
   retro_atomic_store_release_int(&ids->generation, (int)request->generation);
   retro_atomic_store_release_size(&ids->last, (size_t)-1);
   retro_atomic_store_release_size(&ids->first, XNextRequest(g_x11_dpy));

   memset(&swa, 0, sizeof(swa));
   state->colormap = XCreateColormap(g_x11_dpy, root, visual, AllocNone);
   swa.colormap    = state->colormap;
   swa.event_mask  = StructureNotifyMask | FocusChangeMask
      | PropertyChangeMask | KeyPressMask | KeyReleaseMask;
   state->handle   = XCreateWindow(g_x11_dpy, root, x, y, width, height, 0,
         depth, InputOutput, visual,
         CWBackPixel | CWBorderPixel | CWColormap | CWEventMask, &swa);
   retro_atomic_store_release_int(&ids->id[0], (int)state->handle);

   /* Saved bounds are the window's own, frame or not */
   memset(&hints, 0, sizeof(hints));
   hints.flags       = USPosition | USSize | PWinGravity;
   hints.x           = x;
   hints.y           = y;
   hints.width       = width;
   hints.height      = height;
   hints.win_gravity = StaticGravity;
   XSetWMNormalHints(g_x11_dpy, state->handle, &hints);
   XSetWMProtocols(g_x11_dpy, state->handle, &g_x11_quit_atom, 1);
   video_window_title(request, title, sizeof(title));
   /* As the main window's: WM_NAME, and EWMH's in UTF-8 */
   XStoreName(g_x11_dpy, state->handle, title);
#ifdef X_HAVE_UTF8_STRING
   {
      Atom utf8 = XInternAtom(g_x11_dpy, "UTF8_STRING", False);
      if (utf8)
      {
         XChangeProperty(g_x11_dpy, state->handle,
               XInternAtom(g_x11_dpy, "_NET_WM_NAME", False), utf8, 8,
               PropModeReplace, (const unsigned char*)title,
               (int)strlen(title));
         XChangeProperty(g_x11_dpy, state->handle,
               XInternAtom(g_x11_dpy, "_NET_WM_ICON_NAME", False), utf8, 8,
               PropModeReplace, (const unsigned char*)title,
               (int)strlen(title));
      }
   }
#endif
   x11_set_window_attr(g_x11_dpy, state->handle);
   XChangeProperty(g_x11_dpy, state->handle,
         XInternAtom(g_x11_dpy, "_NET_WM_ICON", False), XA_CARDINAL, 32,
         PropModeReplace, (const unsigned char*)x11_retroarch_icon,
         (int)x11_retroarch_icon_len);
   if (request->settings.fullscreen)
      x11_set_net_wm_fullscreen_hint(g_x11_dpy, state->handle);

   state->common.owner                = owner;
   state->common.native               = window;
   state->common.request              = *request;
   state->common.pos                  = VIDEO_POS_PACK(x, y);
   state->wm_normal                   = true;
   state->visual                      = XVisualIDFromVisual(visual);
   video_window_placed(&state->common, VIDEO_POS_PACK(x, y),
         VIDEO_SCALE_PACK(width, height), cpu_features_get_time_usec());
   x11_video_windows[request->screen] = state;
   x11_video_window_count++;

   memset(window, 0, sizeof(*window));
   window->state      = state;
   window->display    = g_x11_dpy;
   window->surface    = (void*)(uintptr_t)state->handle;
   window->kind       = VIDEO_WINDOW_NATIVE_X11;
   window->generation = request->generation;
   window->dims       = VIDEO_SCALE_PACK(width, height);
   window->configured = true;
   return true;
}

void x11_video_window_drawable(video_window_native_t *window,
      void *drawable, XID resource)
{
   x11_video_window_t *state = window ? (x11_video_window_t*)window->state : NULL;
   if (!state)
      return;
   state->drawable = drawable;
   retro_atomic_store_release_int(
         &x11_video_window_ids[state->common.request.screen].id[1],
         (int)resource);
}

void x11_video_window_show(video_window_native_t *window,
      void *drawable, XID resource)
{
   x11_video_window_ids_t *ids;
   x11_video_window_t *state = window ? (x11_video_window_t*)window->state : NULL;
   if (!state)
      return;
   ids             = &x11_video_window_ids[state->common.request.screen];
   x11_video_window_drawable(window, drawable, resource);
   XMapWindow(g_x11_dpy, state->handle);
   if (state->common.request.settings.fullscreen)
      x11_set_net_wm_fullscreen(g_x11_dpy, state->handle);
   retro_atomic_store_release_size(&ids->last, XNextRequest(g_x11_dpy) - 1);
   XFlush(g_x11_dpy);
}

void x11_video_window_update(void *owner, video_window_native_t *window,
      const video_window_request_t *request)
{
   unsigned width, height;
   int x, y;
   video_window_settings_t place;
   const video_window_settings_t *now;
   const video_window_settings_t *was;
   x11_video_window_t *state = window ? (x11_video_window_t*)window->state : NULL;

   if (     !state || state->common.owner != owner || !request
         || state->common.closed
         || request->screen     != state->common.request.screen
         || request->generation != state->common.request.generation)
      return;
   now = &request->settings;
   was = &state->common.request.settings;
   if (     (now->dims && (!VIDEO_SCALE_W(now->dims) || !VIDEO_SCALE_H(now->dims)))
         || (     now->pos        == was->pos
               && now->dims       == was->dims
               && now->pos_set    == was->pos_set
               && now->monitor    == was->monitor
               && now->fullscreen == was->fullscreen))
      return;

   /* A drag not yet out does not overwrite this */
#ifdef HAVE_XCB
   x11_video_window_unjudge(state);
#endif
   state->judge             = false;
   state->common.save_dims  = 0;
   state->common.save_moved = false;

   if (!was->fullscreen && now->fullscreen)
   {
      state->windowed_pos  = state->common.pos;
      state->windowed_dims = window->dims;
   }

   /* Fullscreen on no monitor in particular is on the one it is on */
   place = *now;
   if (now->fullscreen && !now->monitor)
   {
      place.pos     = state->common.pos;
      place.dims    = window->dims;
      place.pos_set = true;
   }
   /* A window again with no bounds of its own: where it stood before */
   else if (was->fullscreen && !now->fullscreen && state->windowed_dims
         && (!now->dims || !now->pos_set))
   {
      place.pos     = state->windowed_pos;
      place.dims    = now->dims ? now->dims : state->windowed_dims;
      place.pos_set = true;
   }
   x11_video_window_place(&place, &x, &y, &width, &height);
   if (!(      was->fullscreen && now->fullscreen
            && state->common.pos   == VIDEO_POS_PACK(x, y)
            && window->dims == VIDEO_SCALE_PACK(width, height)))
   {
      video_window_placed(&state->common, VIDEO_POS_PACK(x, y),
            VIDEO_SCALE_PACK(width, height), cpu_features_get_time_usec());
      /* Window managers keep a fullscreen window where it is */
      if (was->fullscreen)
         x11_video_window_unfullscreen(state->handle);
      XMoveResizeWindow(g_x11_dpy, state->handle, x, y, width, height);
      if (now->fullscreen)
         x11_set_net_wm_fullscreen(g_x11_dpy, state->handle);
      XFlush(g_x11_dpy);
   }
   state->common.request = *request;
}

unsigned x11_video_window_poll(void *owner, video_window_event_t *events,
      unsigned capacity)
{
   x11_video_windows_check_failed();
   x11_video_windows_update_focus();
#ifdef HAVE_XCB
   x11_video_windows_states();
   x11_video_windows_judge();
   x11_video_windows_translated();
#endif
   return video_windows_drain(owner, x11_video_window_at, events, capacity);
}

void x11_video_window_destroy(void *owner, video_window_native_t *window)
{
   size_t last;
   unsigned screen;
   x11_video_window_ids_t *ids, *retired;
   x11_video_window_t *state = window ? (x11_video_window_t*)window->state : NULL;

   if (!state || state->common.owner != owner)
      return;
   screen = state->common.request.screen;
   ids    = &x11_video_window_ids[screen];
#ifdef HAVE_XCB
   if (state->translate)
      xcb_discard_reply(XGetXCBConnection(g_x11_dpy), state->translate);
   if (state->wm_state)
      xcb_discard_reply(XGetXCBConnection(g_x11_dpy), state->wm_state);
   x11_video_window_unjudge(state);
#endif
   retro_atomic_store_release_int(&g_x11_key_windows[screen], 0);
   if (!state->destroyed)
      XDestroyWindow(g_x11_dpy, state->handle);
   XFreeColormap(g_x11_dpy, state->colormap);

   if ((last = retro_atomic_load_acquire_size(&ids->last)) == (size_t)-1)
      last = XNextRequest(g_x11_dpy) - 1;
   retired = &x11_video_window_ids[RETRO_VIDEO_VIEWS_MAX
      + x11_video_window_retired];
   x11_video_window_retired = (x11_video_window_retired + 1)
      % X11_VIDEO_WINDOW_RETIRED;
   retro_atomic_store_release_size(&retired->first, 0);
   retro_atomic_store_release_size(&retired->last, last);
   retro_atomic_store_release_int(&retired->id[0],
         retro_atomic_load_acquire_int(&ids->id[0]));
   retro_atomic_store_release_int(&retired->id[1],
         retro_atomic_load_acquire_int(&ids->id[1]));
   retro_atomic_store_release_size(&retired->first,
         retro_atomic_load_acquire_size(&ids->first));
   retro_atomic_store_release_size(&ids->first, 0);
   retro_atomic_store_release_int(&ids->id[0], 0);
   retro_atomic_store_release_int(&ids->id[1], 0);
   retro_atomic_store_release_int(&ids->generation, 0);

   x11_video_windows[screen] = NULL;
   x11_video_window_count--;
   x11_video_windows_update_focus();
   XFlush(g_x11_dpy);
   free(state);
   memset(window, 0, sizeof(*window));
}

static void x11_video_window_release(x11_video_window_t *state)
{
   video_window_native_t window = state->common.kept;
   state->common.native         = &window;
   x11_video_window_destroy(NULL, &window);
}

#ifdef RARCH_HAVE_X11_MONITORS
static bool x11_video_windows_kept(void)
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (x11_video_windows[i] && !x11_video_windows[i]->common.owner)
         return true;
   return false;
}
#endif

void x11_video_windows_release_kept(void)
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (x11_video_windows[i] && !x11_video_windows[i]->common.owner)
         x11_video_window_release(x11_video_windows[i]);
}

void x11_video_window_keep(void *owner, video_window_native_t *window)
{
   x11_video_window_t *state = window ? (x11_video_window_t*)window->state : NULL;
   if (!state || state->common.owner != owner)
      return;
   x11_video_window_drawable(window, NULL, None);
   state->interval_set = false;
   video_window_hold(&state->common, window);
}

/* The focus back where the user left it: the manager is asked, with the
 * time of the user's last input, where there is one */
static void x11_video_window_refocus(Window win)
{
   Atom active = XInternAtom(g_x11_dpy, "_NET_ACTIVE_WINDOW", False);
   if (x11_check_atom_supported(g_x11_dpy, active))
   {
      XEvent xev               = {0};
      xev.xclient.type         = ClientMessage;
      xev.xclient.send_event   = True;
      xev.xclient.message_type = active;
      xev.xclient.window       = win;
      xev.xclient.format       = 32;
      xev.xclient.data.l[0]    = 1;
      xev.xclient.data.l[1]    = (long)x11_user_time;
      xev.xclient.data.l[2]    = (long)g_x11_win;
      XSendEvent(g_x11_dpy, DefaultRootWindow(g_x11_dpy), False,
            SubstructureRedirectMask | SubstructureNotifyMask, &xev);
   }
   else
   {
      /* Not the user's time: the main window has just taken the focus
       * at CurrentTime, and the server ignores anything older */
      XSetInputFocus(g_x11_dpy, win, RevertToParent, CurrentTime);
   }
   XFlush(g_x11_dpy);
}

/* A desktop companion window just closed: the focus goes back to the
 * video window, but only while the active window is still one of the
 * two given or the video window itself - one the user moved to since
 * keeps it. On the video's own connection, no second one opened. */
bool x11_video_refocus_from(uintptr_t first, uintptr_t second)
{
   Atom active, actual;
   int format;
   unsigned long count, remaining;
   unsigned char *data = NULL;
   Window foreground   = None;
   if (!g_x11_dpy || !g_x11_win)
      return false;
   active = XInternAtom(g_x11_dpy, "_NET_ACTIVE_WINDOW", False);
   if (XGetWindowProperty(g_x11_dpy, DefaultRootWindow(g_x11_dpy),
            active, 0, 1, False, XA_WINDOW, &actual, &format, &count,
            &remaining, &data) == Success
         && actual == XA_WINDOW && format == 32 && count == 1 && data)
      foreground = *(Window*)data;
   if (data)
      XFree(data);
   if (     foreground != (Window)first
         && foreground != (Window)second
         && foreground != g_x11_win)
      return false;
   x11_video_window_refocus(g_x11_win);
   return true;
}

bool x11_video_window_take(void *owner, unsigned screen,
      video_window_native_t *window, unsigned *display, VisualID visual)
{
   x11_video_window_t *state = screen < RETRO_VIDEO_VIEWS_MAX
      ? x11_video_windows[screen] : NULL;
   if (!owner || !state || state->common.owner || !window || window->state)
      return false;
   /* One the user closed meanwhile is taken, for its close to land */
   if (state->destroyed || state->visual != visual)
   {
      x11_video_window_release(state);
      return false;
   }
   video_window_adopt(&state->common, owner, window);
   window->display = g_x11_dpy;
   window->surface = (void*)(uintptr_t)state->handle;
   *display        = state->common.request.display;
   x11_video_windows_update_focus();
   return true;
}

void x11_video_window_taken(video_window_native_t *window)
{
   x11_video_window_t *state = (x11_video_window_t*)window->state;
   if (     state->common.kept_focus && window->presentable
         && !state->common.closed)
      x11_video_window_refocus(state->handle);
}

#ifdef RARCH_HAVE_X11_MONITORS
/* What the context thread last published from the worker */
static video_window_display_t x11_video_monitors[VIDEO_WINDOW_DISPLAYS_MAX];
static unsigned x11_video_monitors_count;
/* The count the last context had up at its teardown */
static unsigned x11_video_monitors_last;
static unsigned x11_video_monitors_serial;
/* From the worker's start to the context's teardown */
static bool x11_video_monitors_on;
static bool x11_video_monitors_published;
/* A context is up that starts the worker once the list is needed */
static bool x11_video_monitors_lazy;
/* The worker has not looked for g_x11_win yet: the frame waits */
static bool x11_video_monitors_pending;
/* Or goes by the last context's list, which stays up until then */
static bool x11_video_monitors_carried;
/* The monitors' bounds the windows were last checked against */
static video_window_rect_t x11_video_monitor_areas[VIDEO_WINDOW_DISPLAYS_MAX];
static unsigned x11_video_monitor_area_count;

/* The monitors changed. A window left on none of @areas, as by a
 * monitor that went, is placed again from its request; the window
 * manager may move the others. Neither move is the user's, so neither
 * is saved. */
static void x11_video_windows_replace(const video_window_rect_t *areas,
      unsigned count)
{
   unsigned i;
   bool moved       = false;
   retro_time_t now = cpu_features_get_time_usec();
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      video_window_rect_t rect;
      unsigned width, height;
      int x, y;
      const video_window_settings_t *settings;
      x11_video_window_t *state = x11_video_windows[i];
      if (!state || state->common.closed)
         continue;
      rect.x = VIDEO_POS_X(state->common.pos);
      rect.y = VIDEO_POS_Y(state->common.pos);
      rect.w = VIDEO_SCALE_W(state->common.native->dims);
      rect.h = VIDEO_SCALE_H(state->common.native->dims);
      if (!video_window_rect_lost(&rect, areas, count))
      {
         video_window_unsettled(&state->common, now);
         continue;
      }
      settings = &state->common.request.settings;
      x11_video_window_place(settings, &x, &y, &width, &height);
      video_window_placed(&state->common, VIDEO_POS_PACK(x, y),
            VIDEO_SCALE_PACK(width, height), now);
      /* Window managers keep a fullscreen window where it is */
      if (settings->fullscreen)
         x11_video_window_unfullscreen(state->handle);
      XMoveResizeWindow(g_x11_dpy, state->handle, x, y, width, height);
      if (settings->fullscreen)
         x11_set_net_wm_fullscreen(g_x11_dpy, state->handle);
      moved = true;
   }
   if (moved)
      XFlush(g_x11_dpy);
}

/* The worker's monitors as the screens' Display setting lists them.
 * Published when they changed, and once per context whatever is up:
 * another platform's list may be. Costs one load until the worker's
 * serial moves. */
static void x11_video_monitors_publish(void)
{
   video_window_display_t *list;
   video_window_rect_t areas[VIDEO_WINDOW_DISPLAYS_MAX];
   const x11_monitors_t *snap;
   unsigned count  = 0;
   bool located    = false;
   bool changed    = false;
   unsigned serial = x11_monitors_serial();
   if (!x11_video_monitors_on || !serial)
   {
      /* None is coming: placed without one */
      if (     x11_video_monitors_pending && !x11_video_monitors_lazy
            && (!x11_video_monitors_on || x11_monitors_state() < 0))
      {
         x11_video_monitors_pending = false;
         x11_video_monitors_carried = false;
         video_driver_publish_window_displays(NULL, 0);
      }
      return;
   }
   if (     x11_video_monitors_published
         && serial == x11_video_monitors_serial)
      return;
   list = video_driver_lend_window_displays();
   if ((snap = x11_monitors_get()))
   {
      unsigned i;
      for (i = 0; i < snap->count && count < VIDEO_WINDOW_DISPLAYS_MAX; i++)
      {
         const x11_monitor_t *mon        = &snap->mon[i];
         video_window_rect_t *area       = &areas[count];
         video_window_display_t *display = &list[count++];
         memset(display, 0, sizeof(*display));
         display->ordinal  = mon->ordinal;
         /* On none, or not looked for yet: the one it was made on */
         display->own      = snap->own >= 0
            ? (int)i == snap->own
            : mon->ordinal == g_x11_screen + 1;
         display->valid    = true;
         display->on       = true;
         display->physical = true;
         display->monitor  = true;
         strlcpy(display->name, mon->name, sizeof(display->name));
         if (VIDEO_SCALE_FITS(mon->w, mon->h))
            display->dims  = VIDEO_SCALE_PACK(mon->w, mon->h);
         area->x           = mon->x;
         area->y           = mon->y;
         area->w           = (int)mon->w;
         area->h           = (int)mon->h;
      }
      serial  = snap->serial;
      located = g_x11_win && snap->win == (unsigned long)g_x11_win;
      changed = count != x11_video_monitor_area_count
         || memcmp(areas, x11_video_monitor_areas, count * sizeof(*areas));
   }
   /* Before placing, which reads a snapshot of its own */
   x11_monitors_put();
   if (changed)
   {
      memcpy(x11_video_monitor_areas, areas, count * sizeof(*areas));
      x11_video_monitor_area_count = count;
      if (x11_video_window_count)
         x11_video_windows_replace(areas, count);
   }
   x11_video_monitors_serial = serial;
   if (x11_video_monitors_carried && !located)
      return;
   if (     x11_video_monitors_published
         && !(x11_video_monitors_pending && located)
         && count == x11_video_monitors_count
         && !memcmp(list, x11_video_monitors, count * sizeof(*list)))
      return;
   memcpy(x11_video_monitors, list, count * sizeof(*list));
   x11_video_monitors_count     = count;
   x11_video_monitors_published = true;
   /* The menu lists them meanwhile; the screens wait for the monitor
    * the window is on, which decides where Auto puts them */
   if (x11_video_monitors_pending && !located)
   {
      video_driver_publish_lent_window_displays(count, true);
      return;
   }
   x11_video_monitors_pending   = false;
   x11_video_monitors_carried   = false;
   video_driver_publish_lent_window_displays(count, false);
}

/* A thread and an X connection, so only for the screens' windows, or a
 * core whose screens' layout goes by the display. From the context's
 * thread; kept once started, as a detached thread cannot be stopped. */
static void x11_video_monitors_start(void)
{
   settings_t *settings = config_get_ptr();
   if (     !settings->bools.video_windows_enable
         && !video_driver_window_displays_wanted())
      return;
   x11_video_monitors_lazy      = false;
   x11_video_monitors_on        = x11_monitors_start(
         DisplayString(g_x11_dpy));
   x11_video_monitors_published = false;
}
#endif

void x11_video_windows_free(void *owner,
      void (*destroy)(void *owner, video_window_native_t *window))
{
#ifdef RARCH_HAVE_X11_MONITORS
   /* The context's monitors go with it, from its own thread */
   x11_video_monitors_on        = false;
   x11_video_monitors_published = false;
   x11_video_monitors_lazy      = false;
   x11_video_monitors_pending   = false;
   x11_video_monitors_carried   = false;
   x11_video_monitors_last      = x11_video_monitors_count;
   x11_video_monitors_count     = 0;
   video_driver_publish_window_displays(NULL, 0);
#endif
   video_windows_sweep(owner, x11_video_window_at, destroy);
}
#endif

bool x11_alive(void *data)
{
#ifdef HAVE_XRANDR
   int randr   = retro_atomic_load_acquire_int(&g_x11_randr_state);
   int rr_base = randr & X11_RANDR_BASE_MASK;
   /* From here on every RandR change reaches the kept refresh rate
    * through this pump. */
   if (rr_base && !(randr & X11_RANDR_PUMPED))
   {
      retro_atomic_fetch_or_int(&g_x11_randr_state, X11_RANDR_PUMPED);
      x11_refresh_invalidate();
   }
#endif

#if defined(HAVE_MENU) && defined(HAVE_RQR)
   x11_qr_tick();
#endif
   while (XPending(g_x11_dpy))
   {
      XEvent event;
      bool filter = false;
      unsigned keycode = 0;

      /* Can get events from older windows. Check this. */
      XNextEvent(g_x11_dpy, &event);

#ifdef HAVE_XRANDR
      /* Screen, crtc or output change, selected on the root window by
       * the X display server. */
      if (     rr_base
            && event.type >= rr_base + RRScreenChangeNotify
            && event.type <= rr_base + RRNotify)
      {
         x11_refresh_invalidate();
#ifdef RARCH_HAVE_X11_MONITORS
         x11_monitors_wake(X11_MONITORS_ENUMERATE);
#endif
         continue;
      }
#endif

#ifdef HAVE_VIDEO_WINDOWS
      if (event.type == KeyPress)
         x11_user_time = event.xkey.time;
      else if (event.type == ButtonPress)
         x11_user_time = event.xbutton.time;
      if (x11_video_window_event(&event))
         continue;
#endif

#if defined(HAVE_MENU) && defined(HAVE_RQR)
      if (x11_qr_event(&event))
         continue;
#endif
      /* IMPORTANT - Get keycode before XFilterEvent
         because the event is localizated after the call */
      keycode = event.xkey.keycode;
      filter  = XFilterEvent(&event, g_x11_win);

      switch (event.type)
      {
         case SelectionClear:
            if (x11_clipboard_release && event.xselectionclear.selection ==
                  XInternAtom(g_x11_dpy, "CLIPBOARD", False) &&
                  XGetSelectionOwner(g_x11_dpy, event.xselectionclear.selection) != g_x11_win)
               x11_clipboard_clear();
            break;
         case SelectionRequest:
            x11_clipboard_request(&event.xselectionrequest);
            break;
         case ClientMessage:
            if (        event.xclient.window    == g_x11_win &&
                  (Atom)event.xclient.data.l[0] == g_x11_quit_atom)
               frontend_driver_set_signal_handler_state(1);
#ifdef HAVE_MENU
            else if (event.xclient.window == g_x11_win)
               x11_dnd_client_message(&event.xclient);
#endif
            break;

#ifdef HAVE_MENU
         case SelectionNotify:
            if (     event.xselection.requestor == g_x11_win
                  && event.xselection.selection
                     == g_x11_dnd_atoms[X11_DND_SELECTION])
               x11_dnd_selection(&event.xselection);
            break;
#endif

         case DestroyNotify:
            if (event.xdestroywindow.window == g_x11_win)
               frontend_driver_set_signal_handler_state(1);
            break;

         case MapNotify:
            if (event.xmap.window == g_x11_win)
            {
               g_x11_mapped = true;
#ifdef RARCH_HAVE_X11_MONITORS
               x11_monitors_window(g_x11_win);
#endif
            }
            break;

         case UnmapNotify:
            if (event.xunmap.window == g_x11_win)
               g_x11_mapped = false;
            break;

         case ConfigureNotify:
            if (event.xconfigure.window == g_x11_win)
            {
               retro_atomic_store_relaxed_int(&g_x11_size,
                     (int)VIDEO_SCALE_PACK(event.xconfigure.width,
                        event.xconfigure.height));
#ifdef HAVE_XRANDR
               x11_refresh_invalidate();
#endif
#ifdef RARCH_HAVE_X11_MONITORS
               /* Perhaps onto another monitor */
               x11_monitors_window(g_x11_win);
#endif
            }
            break;

         /* Grabs leave the focus where it was. */
         case FocusIn:
            if (     event.xfocus.window == g_x11_win
                  && event.xfocus.mode   != NotifyGrab
                  && event.xfocus.mode   != NotifyUngrab
                  && (   event.xfocus.detail == NotifyAncestor
                      || event.xfocus.detail == NotifyInferior
                      || event.xfocus.detail == NotifyNonlinear))
               retro_atomic_store_relaxed_int(&g_x11_focused, 1);
            break;

         case FocusOut:
            if (     event.xfocus.window == g_x11_win
                  && event.xfocus.mode   != NotifyGrab
                  && event.xfocus.mode   != NotifyUngrab
                  && event.xfocus.detail != NotifyPointer)
               retro_atomic_store_relaxed_int(&g_x11_focused, 0);
            break;

         case ButtonPress:
            switch (event.xbutton.button)
            {
               case 1: /* Left click */
                  break;
               case 2: /* Grabbed  */
                       /* Middle click */
                  break;
               case 3: /* Right click */
                  break;
               case 4: /* Grabbed  */
                       /* Scroll up */
               case 5: /* Scroll down */
               case 6: /* Scroll wheel left */
               case 7: /* Scroll wheel right */
               case 8: /* Mouse button 4 */
               case 9: /* Mouse button 5 */
                  x_input_poll_wheel(&event.xbutton, true);
                  break;
            }
            break;

         case EnterNotify:
            retro_atomic_store_relaxed_int(&g_x11_entered, 1);
            break;

         case LeaveNotify:
            retro_atomic_store_relaxed_int(&g_x11_entered, 0);
            break;

         case ButtonRelease:
            switch (event.xbutton.button)
            {
               case 8: /* Mouse button 4 - not handled as click */
               case 9: /* Mouse button 5 - not handled as click */
                  x_input_poll_wheel(&event.xbutton, true);
                  break;
            }
            break;

         case KeyRelease:
            /*  When you receive a key release and the next event
             * is a key press of the same key combination,
             * then it's auto-repeat and the key wasn't
             * actually released. */
            if (XEventsQueued(g_x11_dpy, QueuedAfterReading))
            {
               XEvent next_event;
               XPeekEvent(g_x11_dpy, &next_event);
               if (   next_event.type         == KeyPress
                   && next_event.xkey.time    == event.xkey.time
                   && next_event.xkey.keycode == event.xkey.keycode)
                  break; /* Key wasn't actually released */
            }
         case KeyPress:
            if (event.xkey.window == g_x11_win)
               x11_handle_key_event(keycode, &event, g_x11_xic, filter);
            break;
      }
   }

#ifdef HAVE_VIDEO_WINDOWS
   x11_video_windows_check_failed();
   x11_video_windows_update_focus();
#ifdef HAVE_XCB
   if (x11_video_window_count)
      x11_video_windows_translated();
#endif
#endif
#ifdef RARCH_HAVE_X11_MONITORS
   if (x11_video_monitors_lazy)
      x11_video_monitors_start();
   x11_video_monitors_publish();
#endif

   return !((bool)frontend_driver_get_signal_handler_state());
}

void x11_check_window(void *data, bool *quit,
   bool *resize, unsigned *dims)
{
   unsigned new_dims  = *dims;
#ifdef RARCH_HAVE_DBUS_SCREENSAVER
   if (g_x11_xdg_deferred)
   {
      enum dbus_screensaver_state st = dbus_screensaver_state();
      if (st != DBUS_SCREENSAVER_PENDING)
      {
         g_x11_xdg_deferred = false;
         if (st == DBUS_SCREENSAVER_FAILED)
            x11_xdg_screensaver_fallback(video_driver_window_get());
      }
   }
#endif
   x11_get_video_size(data, &new_dims);

   if (new_dims != *dims)
   {
      *dims  = new_dims;
      *resize = true;
   }

   x11_alive(data);

   *quit = (bool)frontend_driver_get_signal_handler_state();
}

void x11_get_video_size(void *data, unsigned *dims)
{
   if (!g_x11_dpy || g_x11_win == None)
   {
      Display *dpy = (Display*)XOpenDisplay(NULL);
      *dims = VIDEO_SCALE_PACK(0, 0);

      if (dpy)
      {
         int screen = DefaultScreen(dpy);
         *dims = VIDEO_SCALE_PACK(DisplayWidth(dpy, screen),
               DisplayHeight(dpy, screen));
         XCloseDisplay(dpy);
      }
   }
   else
   {
      unsigned size = (unsigned)retro_atomic_load_relaxed_int(&g_x11_size);
      if (VIDEO_SCALE_W(size) && VIDEO_SCALE_H(size))
         *dims = size;
      else
      {
         XWindowAttributes target;
         XGetWindowAttributes(g_x11_dpy, g_x11_win, &target);

         *dims = VIDEO_SCALE_PACK(target.width, target.height);
      }
   }
}

bool x11_has_focus_internal(void *data)
{
   return g_x11_mapped;
}

/* Nothing to present to while the window is unmapped - minimised, on
 * another workspace, or withdrawn. The X server discards the drawing
 * and neither glXSwapBuffers nor a Vulkan present blocks, so with the
 * display as the only pacing the loop would spin. Unfocused is not
 * unmapped and is deliberately not tested here: a visible window that
 * happens not to have the keyboard must keep running at full rate. */
bool x11_window_uncomposed(bool bypass)
{
   char cm[16] = "_NET_WM_CM_S";
   size_t _len = 12;
   int screen;
   if (bypass)
      return true;
   if (!g_x11_dpy)
      return false;
   /* a compositing manager owns this selection of its screen */
   screen      = DefaultScreen(g_x11_dpy);
   if (screen >= 10)
      cm[_len++] = (char)('0' + (screen / 10) % 10);
   cm[_len++]  = (char)('0' + screen % 10);
   cm[_len]    = '\0';
   return XGetSelectionOwner(g_x11_dpy,
         XInternAtom(g_x11_dpy, cm, False)) == None;
}

bool x11_presentable(void *data)
{
   return g_x11_mapped;
}

bool x11_has_focus(void *data)
{
   return (   retro_atomic_load_relaxed_int(&g_x11_focused)
           && g_x11_mapped)
#ifdef HAVE_VIDEO_WINDOWS
      || retro_atomic_load_relaxed_int(&x11_video_windows_focus)
#endif
      || g_x11_true_full;
}

bool x11_connect(void)
{
   frontend_driver_destroy_signal_handler_state();

   /* Keep one g_x11_dpy alive the entire process lifetime.
    * This is necessary for nVidia's EGL implementation for now. */
   if (!g_x11_dpy)
   {
      if (!(g_x11_dpy = XOpenDisplay(NULL)))
         return false;
#ifdef HAVE_VIDEO_WINDOWS
      x11_video_window_error_install();
#endif
   }

#ifdef RARCH_HAVE_X11_MONITORS
   x11_video_monitors_on      = false;
   x11_video_monitors_lazy    = true;
   x11_video_monitors_start();
   /* Before any frame: one without the list would place them blind.
    * Windows kept across a reinit are placed, and the frames that wait
    * would let them go: they stay on the last list, while a worker is
    * there to replace it. */
   x11_video_monitors_pending = true;
   x11_video_monitors_carried = x11_video_monitors_on
      && x11_video_monitors_last && x11_video_windows_kept();
   if (x11_video_monitors_carried)
   {
      x11_video_monitors_count     = x11_video_monitors_last;
      x11_video_monitors_published = true;
      video_driver_publish_window_displays(x11_video_monitors,
            x11_video_monitors_count);
   }
   else
      video_driver_publish_window_displays_pending(NULL, 0);
#endif

#ifdef RARCH_HAVE_DBUS_SCREENSAVER
   dbus_ensure_connection();
#endif

   retro_atomic_store_relaxed_int(&g_x11_size, 0);
   retro_atomic_store_relaxed_int(&g_x11_focused, 0);

   return true;
}

void x11_update_title(void *data)
{
   size_t _len;
   const char *title = video_driver_lend_window_title(&_len, false);
   if (title)
   {
      /* Legacy ICCCM property. Kept for window managers that do not
       * understand EWMH. The encoding of WM_NAME is nominally STRING
       * (Latin-1), but RetroArch's title may contain UTF-8; this is
       * preserved as-is to avoid changing long-standing behaviour for
       * old clients, which is exactly what they receive today. */
      XChangeProperty(g_x11_dpy, g_x11_win, XA_WM_NAME, XA_STRING,
            8, PropModeReplace, (const unsigned char*)title, (int)_len);

#ifdef X_HAVE_UTF8_STRING
      /* EWMH properties. Window managers that implement EWMH prefer
       * _NET_WM_NAME (UTF8_STRING) over WM_NAME, so non-Latin-1 titles
       * (e.g. Japanese ROM names) render correctly. This is purely
       * additive: the atoms are interned at runtime and, if either is
       * unavailable, the legacy WM_NAME above is the sole fallback, so
       * older clients are never broken. */
      {
         Atom XA_NET_WM_NAME      = XInternAtom(g_x11_dpy, "_NET_WM_NAME",      False);
         Atom XA_NET_WM_ICON_NAME = XInternAtom(g_x11_dpy, "_NET_WM_ICON_NAME", False);
         Atom XA_UTF8_STRING      = XInternAtom(g_x11_dpy, "UTF8_STRING",       False);

         if (XA_UTF8_STRING)
         {
            if (XA_NET_WM_NAME)
               XChangeProperty(g_x11_dpy, g_x11_win, XA_NET_WM_NAME,
                     XA_UTF8_STRING, 8, PropModeReplace,
                     (const unsigned char*)title, (int)_len);
            if (XA_NET_WM_ICON_NAME)
               XChangeProperty(g_x11_dpy, g_x11_win, XA_NET_WM_ICON_NAME,
                     XA_UTF8_STRING, 8, PropModeReplace,
                     (const unsigned char*)title, (int)_len);
         }
      }
#endif
   }
}

bool x11_input_ctx_new(bool true_full)
{
   if (!x11_create_input_context(g_x11_dpy, g_x11_win,
            &g_x11_xim, &g_x11_xic))
      return false;

   video_driver_display_type_set(RARCH_DISPLAY_X11);
   video_driver_display_set((uintptr_t)g_x11_dpy);
   video_driver_window_set((uintptr_t)g_x11_win);
   g_x11_true_full       = true_full;
   return true;
}

void x11_input_ctx_destroy(void)
{
   x11_destroy_input_context(&g_x11_xim, &g_x11_xic);
}

void x11_window_destroy(bool fullscreen)
{
#if defined(HAVE_MENU) && defined(HAVE_RQR)
   x11_core_drag_bind(false);
   x11_qr_cancel();
#endif
#ifdef RARCH_HAVE_X11_MONITORS
   x11_monitors_window(0);
#endif
   if (g_x11_win)
      XUnmapWindow(g_x11_dpy, g_x11_win);
   if (!fullscreen)
      XDestroyWindow(g_x11_dpy, g_x11_win);
   x11_clipboard_clear();
   g_x11_win = None;
   retro_atomic_store_release_int(&g_x11_fs_in_place, 0);
   retro_atomic_store_relaxed_int(&g_x11_size, 0);
   retro_atomic_store_relaxed_int(&g_x11_focused, 0);

#ifdef RARCH_HAVE_DBUS_SCREENSAVER
   g_x11_xdg_deferred = false;
   dbus_close_connection();
#endif
}

void x11_colormap_destroy(void)
{
   if (!g_x11_cmap)
      return;

   XFreeColormap(g_x11_dpy, g_x11_cmap);
   g_x11_cmap = None;
}

void x11_install_quit_atom(void)
{
   g_x11_quit_atom = XInternAtom(g_x11_dpy,
         "WM_DELETE_WINDOW", False);
   if (g_x11_quit_atom)
      XSetWMProtocols(g_x11_dpy, g_x11_win, &g_x11_quit_atom, 1);
#if defined(HAVE_VIDEO_WINDOWS) && defined(HAVE_XCB)
   {
      static const char *names[ARRAY_SIZE(x11_video_window_states)] = {
         "_NET_WM_STATE", "_NET_WM_STATE_FULLSCREEN",
         "_NET_WM_STATE_MAXIMIZED_VERT", "_NET_WM_STATE_MAXIMIZED_HORZ",
         "_NET_WM_STATE_HIDDEN" };
      if (!XInternAtoms(g_x11_dpy, (char**)names,
               ARRAY_SIZE(x11_video_window_states), False,
               x11_video_window_states))
         x11_video_window_states[0] = None;
   }
#endif
#ifdef HAVE_MENU
   {
      static const char *names[X11_DND_ATOM_LAST] = {
         "XdndAware", "XdndEnter", "XdndPosition", "XdndStatus",
         "XdndLeave", "XdndDrop", "XdndFinished", "XdndSelection",
         "XdndTypeList", "XdndActionCopy",
#ifdef HAVE_RQR
         "XdndProxy", "TARGETS",
#endif
         "image/png", "image/jpeg",
         "image/webp", "image/gif", "text/uri-list",
         "UTF8_STRING", "text/plain;charset=utf-8", "text/plain" };
      Atom version = 5;
      g_x11_dnd_source = None;
      if (XInternAtoms(g_x11_dpy, (char**)names, X11_DND_ATOM_LAST, False,
               g_x11_dnd_atoms))
         XChangeProperty(g_x11_dpy, g_x11_win,
               g_x11_dnd_atoms[X11_DND_AWARE], XA_ATOM, 32,
               PropModeReplace, (unsigned char*)&version, 1);
   }
#endif
}

static Bool x11_wait_notify(Display *d, XEvent *e, char *arg)
{
   return e->type == MapNotify && e->xmap.window == g_x11_win;
}

/* The map, for as long as a window manager may take over it. One that
 * holds the redirect and never answers the MapRequest must not hold
 * up the start for good: past the wait the window goes on unmapped,
 * and its MapNotify, if it ever comes, reaches the event loop.
 * Bounded by the wait itself, not a clock: poll() on the connection
 * with a timeout, ended by a quiet timeout or by a burst of other
 * events that never brings the map. */
#define X11_MAP_WAIT_MSEC  5000
#define X11_MAP_WAIT_WAKES 256
static bool x11_wait_map(XEvent *event)
{
   unsigned wakes;
   XFlush(g_x11_dpy);
   for (wakes = 0; wakes < X11_MAP_WAIT_WAKES; wakes++)
   {
      struct pollfd fd;
      if (XCheckIfEvent(g_x11_dpy, event, x11_wait_notify, NULL))
         return true;
      fd.fd      = ConnectionNumber(g_x11_dpy);
      fd.events  = POLLIN;
      fd.revents = 0;
      if (poll(&fd, 1, X11_MAP_WAIT_MSEC) == 0)
         return false;
   }
   return XCheckIfEvent(g_x11_dpy, event, x11_wait_notify, NULL);
}

/* Without a window manager no ConfigureNotify follows the map. */
void x11_event_queue_check(XEvent *event)
{
   XWindowAttributes target;
   if (!x11_wait_map(event))
   {
      /* A window manager that went away with the MapRequest unanswered
       * took the map with it: asked again, the server maps the window
       * itself, or a manager there now answers this one */
      XMapWindow(g_x11_dpy, g_x11_win);
      if (!x11_wait_map(event))
         RARCH_WARN("[X11] The window manager has not mapped the window; "
               "going on without it.\n");
   }
#ifdef RARCH_HAVE_X11_MONITORS
   x11_monitors_window(g_x11_win);
#endif
   if (XGetWindowAttributes(g_x11_dpy, g_x11_win, &target))
      retro_atomic_store_relaxed_int(&g_x11_size,
            (int)VIDEO_SCALE_PACK(target.width, target.height));
#ifdef RARCH_HAVE_X11_MONITORS
   /* Before the first frame lays the screens out */
   x11_video_monitors_publish();
#endif
}

static bool x11_check_atom_supported(Display *dpy, Atom atom)
{
   Atom XA_NET_SUPPORTED = XInternAtom(dpy, "_NET_SUPPORTED", True);
   Atom type;
   int format;
   unsigned long nitems      = 0;
   unsigned long bytes_after = 0;
   Atom *prop                = NULL;
   int i;

   if (XA_NET_SUPPORTED == None)
      return false;

   /* On failure XGetWindowProperty() leaves the return parameters
    * undefined, so prop has to start NULL and the status has to be
    * tested -- reading an uninitialised pointer is the one outcome
    * the NULL test below cannot catch.  x11_get_wm_name() a few lines
    * down already does both. */
   if (XGetWindowProperty(dpy, DefaultRootWindow(dpy), XA_NET_SUPPORTED,
         0, UINT_MAX, False, XA_ATOM, &type, &format, &nitems,
         &bytes_after, (unsigned char **)&prop) != Success)
      return false;

   if (!prop)
      return false;

   if (type != XA_ATOM)
   {
      XFree(prop);
      return false;
   }

   for (i = 0; i < (int)nitems; i++)
   {
      if (prop[i] == atom)
      {
         XFree(prop);
         return true;
      }
   }

   XFree(prop);

   return false;
}

bool x11_has_net_wm_fullscreen(Display *dpy)
{
   XA_NET_WM_STATE_FULLSCREEN = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);

   return x11_check_atom_supported(dpy, XA_NET_WM_STATE_FULLSCREEN);
}

void x11_fullscreen_window_made(unsigned dims, bool fullscreen,
      bool true_full)
{
   /* =0 in the environment has a toggle restart the drivers */
   const char *env = getenv("RETROARCH_FULLSCREEN_IN_PLACE");
   bool can        = !true_full && !(env && *env == '0')
      && x11_has_net_wm_fullscreen(g_x11_dpy);
   g_x11_windowed_dims = fullscreen ? 0 : dims;
   retro_atomic_store_release_int(&g_x11_fs_in_place, can);
}

bool x11_fullscreen_in_place(void)
{
   return retro_atomic_load_acquire_int(&g_x11_fs_in_place) != 0;
}

#ifdef HAVE_XINERAMA
/* To monitor @index, a window that is on another */
static void x11_fullscreen_monitor(unsigned index)
{
   Window child;
   XWindowAttributes attr;
   int mon_x, mon_y, x, y;
   unsigned width = 0, height = 0;
   if (     !xinerama_get_coord(g_x11_dpy, index, &mon_x, &mon_y,
               &width, &height)
         || !XGetWindowAttributes(g_x11_dpy, g_x11_win, &attr)
         || !XTranslateCoordinates(g_x11_dpy, g_x11_win, attr.root,
               attr.width / 2, attr.height / 2, &x, &y, &child))
      return;
   if (     x < mon_x || x >= mon_x + (int)width
         || y < mon_y || y >= mon_y + (int)height)
      x11_move_window(g_x11_dpy, g_x11_win, mon_x, mon_y, width, height);
}
#endif

bool x11_fullscreen_change(unsigned dims, bool fullscreen, bool bypass,
      unsigned monitor)
{
   Atom property = XInternAtom(g_x11_dpy,
         "_NET_WM_BYPASS_COMPOSITOR", False);
   bypass        = bypass && fullscreen;

#ifdef HAVE_XINERAMA
   if (fullscreen && monitor)
      x11_fullscreen_monitor(monitor - 1);
#else
   (void)monitor;
#endif
   if (bypass)
   {
      unsigned long value = 1;
      XChangeProperty(g_x11_dpy, g_x11_win, property, XA_CARDINAL, 32,
            PropModeReplace, (const unsigned char*)&value, 1);
   }
   else
      XDeleteProperty(g_x11_dpy, g_x11_win, property);

   x11_set_net_wm_state(g_x11_dpy, g_x11_win, fullscreen
         ? _NET_WM_STATE_ADD : _NET_WM_STATE_REMOVE);

   /* The window manager gives the window back the bounds it had. Not
    * where another size is wanted since, or where it had none: it
    * started fullscreen, and goes in the middle of where it is. */
   if (!fullscreen && dims && dims != g_x11_windowed_dims)
   {
      unsigned width  = VIDEO_SCALE_W(dims);
      unsigned height = VIDEO_SCALE_H(dims);
      if (g_x11_windowed_dims)
         XResizeWindow(g_x11_dpy, g_x11_win, width, height);
      else
      {
         Window child;
         XWindowAttributes attr;
         int x = 0, y = 0;
         if (     XGetWindowAttributes(g_x11_dpy, g_x11_win, &attr)
               && XTranslateCoordinates(g_x11_dpy, g_x11_win, attr.root,
                  (attr.width - (int)width) / 2,
                  (attr.height - (int)height) / 2, &x, &y, &child))
            XMoveResizeWindow(g_x11_dpy, g_x11_win, MAX(x, 0), MAX(y, 0),
                  width, height);
         else
            XResizeWindow(g_x11_dpy, g_x11_win, width, height);
      }
   }
   if (!fullscreen)
      g_x11_windowed_dims = dims;
   x11_show_mouse(NULL, !fullscreen);
   XFlush(g_x11_dpy);
   return x11_window_uncomposed(bypass);
}

char *x11_get_wm_name(Display *dpy)
{
   Atom type;
   int  format;
   Window window;
   Atom XA_NET_SUPPORTING_WM_CHECK = XInternAtom(g_x11_dpy, "_NET_SUPPORTING_WM_CHECK", False);
   Atom XA_NET_WM_NAME             = XInternAtom(g_x11_dpy, "_NET_WM_NAME", False);
   Atom XA_UTF8_STRING             = XInternAtom(g_x11_dpy, "UTF8_STRING", False);
   unsigned long nitems            = 0;
   unsigned long bytes_after       = 0;
   char *title                     = NULL;
   unsigned char *propdata         = NULL;

   if (!XA_NET_SUPPORTING_WM_CHECK || !XA_NET_WM_NAME)
      return NULL;

   if (!(XGetWindowProperty(dpy,
                               DefaultRootWindow(dpy),
                               XA_NET_SUPPORTING_WM_CHECK,
                               0,
                               1,
                               False,
                               XA_WINDOW,
                               &type,
                               &format,
                               &nitems,
                               &bytes_after,
                               &propdata) == Success &&
		   propdata))
	   return NULL;

   /* A _NET_SUPPORTING_WM_CHECK that exists but carries nothing still
    * yields a non-NULL propdata; reading element zero of it is out of
    * bounds. */
   if (nitems < 1)
   {
      XFree(propdata);
      return NULL;
   }

   window = ((Window *) propdata)[0];

   XFree(propdata);

   if (!(XGetWindowProperty(dpy,
                               window,
                               XA_NET_WM_NAME,
                               0,
                               8192,
                               False,
                               XA_UTF8_STRING,
                               &type,
                               &format,
                               &nitems,
                               &bytes_after,
                               &propdata) == Success
		   && propdata))
	   return NULL;

   title = strdup((char *) propdata);
   XFree(propdata);

   return title;
}
