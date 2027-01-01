/* What a fullscreen toggle in place asks the X server for, and when it
 * may be one. The window manager's part is not here: it is asked. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>

typedef unsigned long Atom;
typedef unsigned long Window;
typedef struct { int unused; } Display;
typedef struct
{
   int type, send_event, format;
   Atom message_type;
   Window window;
   struct { long l[5]; } data;
} client_t;
typedef union { client_t xclient; } XEvent;
typedef struct { int width, height; Window root; } XWindowAttributes;
#define True  1
#define False 0
#define ClientMessage 33
#define SubstructureRedirectMask 1
#define SubstructureNotifyMask   2
#define PropModeReplace 0
#define XA_CARDINAL     6
#define _NET_WM_STATE_REMOVE 0
#define _NET_WM_STATE_ADD    1
#define VIDEO_SCALE_PACK(w, h) (((unsigned)(h) << 16) | (unsigned)(w))
#define VIDEO_SCALE_W(d) ((d) & 0xffff)
#define VIDEO_SCALE_H(d) ((d) >> 16)
#define DefaultRootWindow(dpy) ((void)(dpy), (Window)1)

static Display display;
static Display *g_x11_dpy = &display;
static Window g_x11_win   = 7;
static Atom XA_NET_WM_STATE, XA_NET_WM_STATE_FULLSCREEN;
static retro_atomic_int_t g_x11_fs_in_place;
static unsigned g_x11_windowed_dims;

static bool supported;
static unsigned failures;
/* What was asked, in order */
static char asked[256];
static void note(const char *what)
{ strcat(asked, what); strcat(asked, ";"); }
#define CHECK_ASKED(want) do { if (strcmp(asked, want)) { failures++; \
   fprintf(stderr, "FAIL line %d: asked \"%s\", wanted \"%s\"\n", \
         __LINE__, asked, want); } asked[0] = '\0'; } while (0)
#define CHECK(x) do { if (!(x)) { failures++; \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static Atom XInternAtom(Display *d, const char *name, int only)
{
   (void)d; (void)only;
   return !strcmp(name, "_NET_WM_STATE") ? 10
      : !strcmp(name, "_NET_WM_STATE_FULLSCREEN") ? 11 : 12;
}
static void XSendEvent(Display *d, Window w, int prop, long mask, XEvent *e)
{
   (void)d; (void)prop;
   CHECK(w == 1 && mask == 3 && e->xclient.type == ClientMessage
         && e->xclient.window == g_x11_win && e->xclient.message_type == 10
         && e->xclient.format == 32 && e->xclient.data.l[1] == 11);
   note(e->xclient.data.l[0] ? "add" : "remove");
}
static void XChangeProperty(Display *d, Window w, Atom prop, Atom type,
      int format, int mode, const unsigned char *data, int n)
{
   (void)d; (void)mode;
   /* format 32 is read as longs */
   CHECK(w == g_x11_win && prop == 12 && type == XA_CARDINAL
         && format == 32 && n == 1 && *(const unsigned long*)(const void*)data == 1);
   note("bypass");
}
static void XDeleteProperty(Display *d, Window w, Atom prop)
{ (void)d; CHECK(w == g_x11_win && prop == 12); note("composed"); }
static void XResizeWindow(Display *d, Window w, unsigned width, unsigned height)
{
   char s[32];
   (void)d; (void)w;
   sprintf(s, "size %ux%u", width, height);
   note(s);
}
static void XMoveResizeWindow(Display *d, Window w, int x, int y,
      unsigned width, unsigned height)
{
   char s[48];
   (void)d; (void)w;
   sprintf(s, "bounds %d,%d %ux%u", x, y, width, height);
   note(s);
}
static int XGetWindowAttributes(Display *d, Window w, XWindowAttributes *a)
{
   (void)d; (void)w;
   a->width = 1920; a->height = 1080; a->root = 1;
   return 1;
}
/* The window lies on a second monitor */
static int XTranslateCoordinates(Display *d, Window w, Window root,
      int x, int y, int *out_x, int *out_y, Window *child)
{
   (void)d; (void)w; (void)root;
   *out_x = x + 1920; *out_y = y; *child = 0;
   return 1;
}
static void XFlush(Display *d) { (void)d; note("flush"); }
static bool x11_has_net_wm_fullscreen(Display *d) { (void)d; return supported; }
static bool x11_window_uncomposed(bool bypass) { return bypass; }
static void x11_show_mouse(void *data, bool state)
{ (void)data; note(state ? "cursor" : "no cursor"); }
#ifdef _WIN32
#define setenv(n, v, o) _putenv_s(n, v)
#define unsetenv(n)     _putenv_s(n, "")
#else
extern int setenv(const char *name, const char *value, int overwrite);
extern int unsetenv(const char *name);
#endif

#include "shipping.inc"

int main(void)
{
   const unsigned small = VIDEO_SCALE_PACK(960, 720);
   const unsigned big   = VIDEO_SCALE_PACK(1280, 960);
   retro_atomic_int_init(&g_x11_fs_in_place, 0);
   unsetenv("RETROARCH_FULLSCREEN_IN_PLACE");

   /* When it may be one */
   CHECK(!x11_fullscreen_in_place());
   x11_fullscreen_window_made(small, false, false);
   CHECK(!x11_fullscreen_in_place()); /* nobody to ask */
   supported = true;
   x11_fullscreen_window_made(small, true, true);
   CHECK(!x11_fullscreen_in_place()); /* the display's mode was changed */
   setenv("RETROARCH_FULLSCREEN_IN_PLACE", "0", 1);
   x11_fullscreen_window_made(small, false, false);
   CHECK(!x11_fullscreen_in_place());
   unsetenv("RETROARCH_FULLSCREEN_IN_PLACE");
   x11_fullscreen_window_made(small, false, false);
   CHECK(x11_fullscreen_in_place());

   /* There and back: the window manager has the bounds it had */
   CHECK(!x11_fullscreen_change(0, true, false, 0));
   CHECK_ASKED("composed;add;no cursor;flush;");
   CHECK(!x11_fullscreen_change(small, false, false, 0));
   CHECK_ASKED("composed;remove;cursor;flush;");

   /* Past a compositor, while fullscreen alone */
   CHECK(x11_fullscreen_change(0, true, true, 0));
   CHECK_ASKED("bypass;add;no cursor;flush;");
   CHECK(!x11_fullscreen_change(small, false, true, 0));
   CHECK_ASKED("composed;remove;cursor;flush;");

   /* Another size since: asked for after the state, once */
   x11_fullscreen_change(0, true, false, 0);
   asked[0] = '\0';
   x11_fullscreen_change(big, false, false, 0);
   CHECK_ASKED("composed;remove;size 1280x960;cursor;flush;");
   x11_fullscreen_change(0, true, false, 0);
   asked[0] = '\0';
   x11_fullscreen_change(big, false, false, 0);
   CHECK_ASKED("composed;remove;cursor;flush;");

   /* Started fullscreen: in the middle of its monitor */
   x11_fullscreen_window_made(VIDEO_SCALE_PACK(1920, 1080), true, false);
   x11_fullscreen_change(small, false, false, 0);
   CHECK_ASKED("composed;remove;bounds 2400,180 960x720;cursor;flush;");

   if (!failures)
      puts("PASS X11 fullscreen toggle: when in place, bounds, compositor and cursor");
   return failures ? 1 : 0;
}
