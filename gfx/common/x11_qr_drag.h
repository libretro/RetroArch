/* Xdnd source for the main menu window. All state belongs to the X pump. */
#ifndef X11_QR_DRAG_H
#define X11_QR_DRAG_H

#include <X11/keysym.h>
#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include <formats/rqr.h>
#include "../../menu/menu_qr.h"

/* A one-bit square at most 640 pixels across fits in a single stored
 * DEFLATE block, including one filter byte per scanline. Write the runs
 * into IDAT itself, with no second image or compression workspace. */
#define QR_PNG_LIMIT 640
#define QR_PNG_BYTES (68 + (QR_PNG_LIMIT/8 + 1)*QR_PNG_LIMIT)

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

static unsigned qr_png_write(uint8_t *buf, const rqr_grid_t *grid)
{
   struct qr_png_rows rows;
   unsigned n = grid->bytes[0]+8;
   unsigned side = QR_PNG_LIMIT/n*n;
   unsigned len;
   rows.pitch = 1+(side+7)/8;
   rows.pixels = buf+48;
   len = rows.pitch*side;
   if (rqr_draw(grid, side, qr_png_rect, &rows) != side)
      return 0;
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
   qr_png_u32(buf+48+len, encoding_adler32(1, rows.pixels, len));
   qr_png_u32(buf+52+len, encoding_crc32(0, buf+37, len+15));
   memcpy(buf+56+len, "\0\0\0\0IEND\256\102\140\202", 12);
   return len+68;
}

static struct qr_drag_state
{
   unsigned ticket, length;
   int x, y;
   bool text, waiting, accepted, moved, released, dropped;
   Window target, proxy;
   long version;
   Time time;
   retro_time_t deadline;
   uint8_t bytes[QR_PNG_BYTES];
} qr_drag;

static void *x11_qr_pack(const menu_qr_export_t *view)
{
   if (view->text)
   {
      if (view->length > sizeof(qr_drag.bytes))
         return NULL;
      /* X selection requests may arrive after the menu loan expires. */
      memcpy(qr_drag.bytes, view->text, view->length);
      qr_drag.length = (unsigned)view->length;
   }
   else
      qr_drag.length = qr_png_write(qr_drag.bytes, view->grid);
   return qr_drag.length ? qr_drag.bytes : NULL;
}

/* A destination can disappear between hit-testing and XSendEvent.
 * Scope BadWindow handling to our display and the current operation,
 * draining asynchronous sends before restoring the previous handler. */
static XErrorHandler x11_qr_previous;
static unsigned long x11_qr_first;

static int x11_qr_error(Display *dpy, XErrorEvent *error)
{
   if (dpy == g_x11_dpy && error->error_code == BadWindow &&
         error->serial >= x11_qr_first)
      return 0;
   return x11_qr_previous ? x11_qr_previous(dpy, error) : 0;
}

static void x11_qr_begin(void)
{
   x11_qr_first = NextRequest(g_x11_dpy);
   x11_qr_previous = XSetErrorHandler(x11_qr_error);
}

static void x11_qr_end(void)
{
   if (NextRequest(g_x11_dpy) != x11_qr_first &&
         LastKnownRequestProcessed(g_x11_dpy) + 1 != NextRequest(g_x11_dpy))
      XSync(g_x11_dpy, False);
   XSetErrorHandler(x11_qr_previous);
}

static void x11_qr_send(Atom message, long a, long b, long c, long d)
{
   XEvent e = {0};
   e.xclient.type = ClientMessage;
   e.xclient.display = g_x11_dpy;
   e.xclient.window = qr_drag.target;
   e.xclient.message_type = message;
   e.xclient.format = 32;
   e.xclient.data.l[0] = g_x11_win;
   e.xclient.data.l[1] = a;
   e.xclient.data.l[2] = b;
   e.xclient.data.l[3] = c;
   e.xclient.data.l[4] = d;
   XSendEvent(g_x11_dpy, qr_drag.proxy, False, NoEventMask, &e);
}

static void x11_qr_reset(void)
{
   Atom selection = g_x11_dnd_atoms[X11_DND_SELECTION];
   if (!qr_drag.ticket)
      return;
   if (!qr_drag.released)
      XUngrabPointer(g_x11_dpy, CurrentTime);
   if (qr_drag.target && !qr_drag.dropped)
      x11_qr_send(g_x11_dnd_atoms[X11_DND_LEAVE], 0, 0, 0, 0);
   if (qr_drag.length && XGetSelectionOwner(g_x11_dpy, selection) == g_x11_win)
      XSetSelectionOwner(g_x11_dpy, selection, None, qr_drag.time);
   memset(&qr_drag, 0, offsetof(struct qr_drag_state, bytes) + qr_drag.length);
   XFlush(g_x11_dpy);
}

static unsigned long x11_qr_property(Window window, Atom prop, Atom type)
{
   Atom actual;
   int fmt;
   unsigned long n, left, value = 0;
   unsigned char *data = NULL;
   if (XGetWindowProperty(g_x11_dpy, window, prop, 0, 1, False, type,
            &actual, &fmt, &n, &left, &data) == Success &&
         actual == type && fmt == 32 && n && data)
      value = *(unsigned long*)data;
   if (data)
      XFree(data);
   return value;
}

/* Descend through window-manager frames to the first aware window.
 * A proxy is valid only if it points to itself too. */
static Window x11_qr_target(Window root, int x, int y, Window *proxy, long *version)
{
   Window parent = root, child;
   int u, v, depth;
   Atom proxy_atom = g_x11_dnd_atoms[X11_DND_PROXY];
   for (depth = 0; depth < 32; depth++)
   {
      Window peer;
      unsigned long aware;
      if (!XTranslateCoordinates(g_x11_dpy, root, parent, x, y, &u, &v, &child)
            || !child || child == g_x11_win)
         break;
      /* Do not fetch allocated property replies for every motion
       * within the negotiated target. */
      if (child == qr_drag.target)
      {
         *proxy = qr_drag.proxy;
         *version = qr_drag.version;
         return child;
      }
      peer = x11_qr_property(child, proxy_atom, XA_WINDOW);
      if (!peer || x11_qr_property(peer, proxy_atom, XA_WINDOW) != peer)
         peer = child;
      aware = x11_qr_property(peer, g_x11_dnd_atoms[X11_DND_AWARE], XA_ATOM);
      if (aware >= 3 && peer != g_x11_win)
      {
         *proxy = peer;
         *version = aware > 5 ? 5 : (long)aware;
         return child;
      }
      parent = child;
   }
   return None;
}

static void x11_qr_position(void)
{
   unsigned xy = ((unsigned)qr_drag.x << 16) | (qr_drag.y & 65535);
   x11_qr_send(g_x11_dnd_atoms[X11_DND_POSITION], 0, xy, qr_drag.time,
         g_x11_dnd_atoms[X11_DND_ACTION_COPY]);
   qr_drag.waiting = true;
   qr_drag.moved = false;
}

static void x11_qr_motion(Window root, int x, int y, Time time)
{
   const Atom *a = g_x11_dnd_atoms;
   Window target, proxy = None;
   long version = 0;
   if (!qr_drag.length)
   {
      if (abs(x-qr_drag.x) < 5 && abs(y-qr_drag.y) < 5)
         return;
      if (!menu_qr_drag_export(qr_drag.ticket, qr_drag.text, x11_qr_pack))
      {
         x11_qr_reset();
         return;
      }
      XSetSelectionOwner(g_x11_dpy, a[X11_DND_SELECTION], g_x11_win, time);
      if (XGetSelectionOwner(g_x11_dpy, a[X11_DND_SELECTION]) != g_x11_win)
      {
         x11_qr_reset();
         return;
      }
   }
   target = x11_qr_target(root, x, y, &proxy, &version);
   qr_drag.moved |= qr_drag.x != x || qr_drag.y != y;
   qr_drag.x = x;
   qr_drag.y = y;
   qr_drag.time = time;
   if (target != qr_drag.target || proxy != qr_drag.proxy)
   {
      if (qr_drag.target)
         x11_qr_send(a[X11_DND_LEAVE], 0, 0, 0, 0);
      qr_drag.target = target;
      qr_drag.proxy = proxy;
      qr_drag.version = version;
      qr_drag.waiting = qr_drag.accepted = false;
      if (target)
      {
         x11_qr_send(a[X11_DND_ENTER], version << 24,
               a[qr_drag.text ? X11_DND_UTF8 : X11_DND_PNG],
               qr_drag.text ? a[X11_DND_TEXT_UTF8] : None,
               qr_drag.text ? a[X11_DND_TEXT] : None);
         qr_drag.moved = true;
      }
   }
   if (target && qr_drag.moved && !qr_drag.waiting)
      x11_qr_position();
}

static void x11_qr_drop(void)
{
   if (!qr_drag.target || !qr_drag.accepted)
   {
      x11_qr_reset();
      return;
   }
   x11_qr_send(g_x11_dnd_atoms[X11_DND_DROP], 0, qr_drag.time, 0, 0);
   qr_drag.dropped = true;
   qr_drag.deadline = cpu_features_get_time_usec()+5000000;
}

static void x11_qr_request(const XSelectionRequestEvent *r)
{
   const Atom *a = g_x11_dnd_atoms;
   Atom prop = r->property ? r->property : r->target;
   Atom types[4];
   int i, count = 1;
   XEvent reply = {0};
   reply.xselection.type = SelectionNotify;
   reply.xselection.requestor = r->requestor;
   reply.xselection.selection = r->selection;
   reply.xselection.target = r->target;
   reply.xselection.time = r->time;
   types[0] = a[X11_DND_TARGETS];
   if (qr_drag.text)
   {
      types[count++] = a[X11_DND_UTF8];
      types[count++] = a[X11_DND_TEXT_UTF8];
      types[count++] = a[X11_DND_TEXT];
   }
   else
      types[count++] = a[X11_DND_PNG];
   for (i = 0; i < count; i++)
   {
      if (types[i] != r->target)
         continue;
      if (!i)
         XChangeProperty(g_x11_dpy, r->requestor, prop, XA_ATOM, 32,
               PropModeReplace, (unsigned char*)types, count);
      else if (qr_drag.dropped)
      {
         unsigned pos = 0;
         unsigned limit = (unsigned)(XMaxRequestSize(g_x11_dpy)-8)*4;
         while (pos < qr_drag.length)
         {
            unsigned chunk = qr_drag.length-pos;
            if (chunk > limit)
               chunk = limit;
            XChangeProperty(g_x11_dpy, r->requestor, prop, r->target, 8,
                  pos ? PropModeAppend : PropModeReplace, qr_drag.bytes+pos, chunk);
            pos += chunk;
         }
      }
      else
         break;
      reply.xselection.property = prop;
      break;
   }
   XSendEvent(g_x11_dpy, r->requestor, False, NoEventMask, &reply);
}

static bool x11_qr_dispatch(XEvent *e)
{
   const Atom *a = g_x11_dnd_atoms;
   if (!qr_drag.ticket)
   {
      if (e->type == ButtonPress && e->xbutton.button == Button1 &&
            e->xbutton.window == g_x11_win && a[X11_DND_SELECTION] &&
            menu_qr_active())
      {
         unsigned dims = (unsigned)retro_atomic_load_relaxed_int(&g_x11_size);
         unsigned ticket = menu_qr_drag_hit(e->xbutton.x, e->xbutton.y,
               VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
         if (ticket && XGrabPointer(g_x11_dpy, g_x11_win, False,
                  PointerMotionMask | ButtonPressMask | ButtonReleaseMask,
                  GrabModeAsync, GrabModeAsync, None, None, e->xbutton.time)
               == GrabSuccess)
         {
            qr_drag.ticket = ticket;
            qr_drag.text = (e->xbutton.state & ShiftMask) != 0;
            qr_drag.x = e->xbutton.x_root;
            qr_drag.y = e->xbutton.y_root;
            qr_drag.time = e->xbutton.time;
            qr_drag.deadline = cpu_features_get_time_usec()+30000000;
            return true;
         }
      }
      return false;
   }
   if (e->type == SelectionRequest && e->xselectionrequest.selection ==
         a[X11_DND_SELECTION] && e->xselectionrequest.owner == g_x11_win)
   {
      x11_qr_request(&e->xselectionrequest);
      return true;
   }
   if (e->type == SelectionClear && e->xselectionclear.selection ==
         a[X11_DND_SELECTION] && XGetSelectionOwner(g_x11_dpy,
            a[X11_DND_SELECTION]) != g_x11_win)
   {
      x11_qr_reset();
      return true;
   }
   if (e->xany.window != g_x11_win)
      return false;
   if (e->type == UnmapNotify || e->type == DestroyNotify ||
         (e->type == FocusOut && e->xfocus.mode == NotifyNormal && !qr_drag.released))
   {
      x11_qr_reset();
      return false;
   }
   if (!qr_drag.released)
   {
      if (e->type == MotionNotify)
      {
         x11_qr_motion(e->xmotion.root, e->xmotion.x_root,
               e->xmotion.y_root, e->xmotion.time);
         return true;
      }
      if (e->type == ButtonRelease && e->xbutton.button == Button1)
      {
         XUngrabPointer(g_x11_dpy, e->xbutton.time);
         qr_drag.released = true;
         qr_drag.deadline = cpu_features_get_time_usec()+1000000;
         x11_qr_motion(e->xbutton.root, e->xbutton.x_root,
               e->xbutton.y_root, e->xbutton.time);
         if (qr_drag.ticket && !qr_drag.waiting)
            x11_qr_drop();
         return true;
      }
      if (e->type == ButtonPress ||
            (e->type == KeyPress && XLookupKeysym(&e->xkey, 0) == XK_Escape))
      {
         x11_qr_reset();
         return true;
      }
   }
   if (e->type == ClientMessage && e->xclient.format == 32 &&
         qr_drag.target && (Window)e->xclient.data.l[0] == qr_drag.target)
   {
      if (e->xclient.message_type == a[X11_DND_STATUS] && qr_drag.waiting)
      {
         qr_drag.waiting = false;
         qr_drag.accepted = (e->xclient.data.l[1] & 1) &&
               (Atom)e->xclient.data.l[4] == a[X11_DND_ACTION_COPY];
         if (qr_drag.moved)
            x11_qr_position();
         else if (qr_drag.released)
            x11_qr_drop();
         return true;
      }
      if (e->xclient.message_type == a[X11_DND_FINISHED] && qr_drag.dropped)
      {
         x11_qr_reset();
         return true;
      }
   }
   return false;
}

static bool x11_qr_event(XEvent *e)
{
   bool handled;
   if (!qr_drag.ticket)
      return e->type == ButtonPress && x11_qr_dispatch(e);
   /* Sample the last motion before a change of state. Do not query
    * the window tree for every queued high-rate mouse event. */
   if (e->type == MotionNotify && e->xmotion.window == g_x11_win &&
         XEventsQueued(g_x11_dpy, QueuedAlready))
   {
      XEvent next;
      XPeekEvent(g_x11_dpy, &next);
      if (next.type == MotionNotify && next.xmotion.window == g_x11_win)
         return true;
   }
   x11_qr_begin();
   handled = x11_qr_dispatch(e);
   x11_qr_end();
   return handled;
}

static void x11_qr_cancel(void)
{
   if (qr_drag.ticket)
   {
      x11_qr_begin();
      x11_qr_reset();
      x11_qr_end();
   }
}

static void x11_qr_tick(void)
{
   if (qr_drag.ticket && ((!qr_drag.dropped && !menu_qr_active()) ||
            (qr_drag.deadline && cpu_features_get_time_usec() >= qr_drag.deadline)))
      x11_qr_cancel();
}
#endif
