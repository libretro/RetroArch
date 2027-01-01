/* A fullscreen toggle of a real SDL2 window: what becomes of the window,
 * and that SDL, which waits for the window manager, is not asked. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>
#include <SDL_syswm.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <boolean.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#define SDL2_X11_FULLSCREEN
#define _NET_WM_STATE_REMOVE 0
#define _NET_WM_STATE_ADD    1
#define VIDEO_SCALE_PACK(w, h) (((unsigned)(h) << 16) | (unsigned)(w))
#define VIDEO_SCALE_W(d) ((d) & 0xffff)
#define VIDEO_SCALE_H(d) ((d) >> 16)

static Atom XA_NET_WM_STATE, XA_NET_WM_STATE_FULLSCREEN;
static unsigned failures, sdl_asked;
#define CHECK(x) do { if (!(x)) { failures++; \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static int asked_set_fullscreen(SDL_Window *win, Uint32 flags)
{
   sdl_asked++;
   return SDL_SetWindowFullscreen(win, flags);
}
#define SDL_SetWindowFullscreen asked_set_fullscreen

bool x11_has_net_wm_fullscreen(Display *dpy);
#include "shipping.inc"

/* Until SDL says the window has the size, as the drivers hear of it */
static bool becomes(SDL_Window *win, int width, int height)
{
   SDL_Event event;
   int w, h;
   Uint32 end = SDL_GetTicks() + 5000;
   for (;;)
   {
      SDL_GetWindowSize(win, &w, &h);
      if (w == width && h == height)
         return true;
      if (SDL_TICKS_PASSED(SDL_GetTicks(), end))
         break;
      SDL_WaitEventTimeout(&event, 100);
   }
   fprintf(stderr, "is %dx%d, not %dx%d\n", w, h, width, height);
   return false;
}

static bool held(SDL_Window *win, int width, int height)
{
   SDL_SysWMinfo info;
   XSizeHints hints;
   long supplied;
   memset(&hints, 0, sizeof(hints));
   if (!sdl2_x11_window(win, &info))
      return false;
   XGetWMNormalHints(info.info.x11.display, info.info.x11.window,
         &hints, &supplied);
   if (!width)
      return !(hints.flags & (PMinSize | PMaxSize));
   return (hints.flags & PMinSize) && (hints.flags & PMaxSize)
      && hints.min_width  == width  && hints.max_width  == width
      && hints.min_height == height && hints.max_height == height;
}

static bool lists_windows(Display *dpy)
{
   Atom type;
   int format;
   unsigned long count, after;
   unsigned char *data = NULL;
   Atom list           = XInternAtom(dpy, "_NET_CLIENT_LIST", False);
   if (XGetWindowProperty(dpy, DefaultRootWindow(dpy), list, 0, 1, False,
            XA_WINDOW, &type, &format, &count, &after, &data) != Success)
      return false;
   if (data)
      XFree(data);
   return type == XA_WINDOW;
}

static void toggles(Uint32 flags, const SDL_DisplayMode *mode)
{
   const unsigned small = VIDEO_SCALE_PACK(400, 300);
   const unsigned other = VIDEO_SCALE_PACK(500, 360);
   bool full            = (flags & SDL_WINDOW_FULLSCREEN) != 0;
   unsigned windowed    = full ? 0 : small;
   int i, x, y, x2, y2;
   SDL_Window *win      = SDL_CreateWindow("toggle", SDL_WINDOWPOS_CENTERED,
         SDL_WINDOWPOS_CENTERED, full ? mode->w : 400, full ? mode->h : 300,
         flags);
   CHECK(win != NULL);
   if (!win)
      return;
   sdl2_fullscreen_window_made(win);
   CHECK(sdl2_fullscreen_in_place());
   sdl_asked = 0;
   if (full)
   {
      /* SDL made it so, and undoes it */
      CHECK(becomes(win, mode->w, mode->h));
      CHECK(sdl2_window_change_fullscreen(win, small, &windowed, false));
      CHECK(sdl_asked == 1 && windowed == small);
      CHECK(becomes(win, 400, 300));
      sdl_asked = 0;
   }
   SDL_PumpEvents();
   SDL_GetWindowPosition(win, &x, &y);
   for (i = 0; i < 3; i++)
   {
      CHECK(sdl2_window_change_fullscreen(win, 0, &windowed, true));
      CHECK(becomes(win, mode->w, mode->h));
      if (!(flags & SDL_WINDOW_RESIZABLE))
         CHECK(held(win, 0, 0));
      CHECK(sdl2_window_change_fullscreen(win, small, &windowed, false));
      CHECK(becomes(win, 400, 300));
      if (!(flags & SDL_WINDOW_RESIZABLE))
         CHECK(held(win, 400, 300));
   }
   SDL_GetWindowPosition(win, &x2, &y2);
   CHECK(x == x2 && y == y2);
   CHECK(!sdl_asked);
   /* Another size since */
   CHECK(sdl2_window_change_fullscreen(win, 0, &windowed, true));
   CHECK(becomes(win, mode->w, mode->h));
   CHECK(sdl2_window_change_fullscreen(win, other, &windowed, false));
   CHECK(windowed == other);
   CHECK(becomes(win, 500, 360));
   SDL_DestroyWindow(win);
}

int main(int argc, char **argv)
{
   SDL_DisplayMode mode;
   retro_atomic_int_init(&sdl2_fs_in_place, 0);
   if (SDL_Init(SDL_INIT_VIDEO) || SDL_GetDesktopDisplayMode(0, &mode))
   {
      fprintf(stderr, "no SDL video: %s\n", SDL_GetError());
      return 1;
   }
   if (argc > 1 && !strcmp(argv[1], "managed"))
   {
      /* Openbox is still coming up: it says what it can do before it
       * takes windows, and lists those it has once it does. SDL waits
       * for good for one it missed. */
      Display *dpy = XOpenDisplay(NULL);
      Uint32 end   = SDL_GetTicks() + 10000;
      while (!(lists_windows(dpy) && x11_has_net_wm_fullscreen(dpy))
            && !SDL_TICKS_PASSED(SDL_GetTicks(), end))
         SDL_Delay(20);
      XCloseDisplay(dpy);
      toggles(SDL_WINDOW_RESIZABLE, &mode);
      toggles(0, &mode);
      toggles(SDL_WINDOW_FULLSCREEN_DESKTOP, &mode);
   }
   else
   {
      /* Nobody to ask: SDL's window would stay as it is */
      SDL_Window *win = SDL_CreateWindow("alone", 0, 0, 400, 300, 0);
      sdl2_fullscreen_window_made(win);
      CHECK(!sdl2_fullscreen_in_place());
      SDL_DestroyWindow(win);
   }
   SDL_Quit();
   if (!failures)
      printf("PASS SDL2 fullscreen toggle: %s\n", argc > 1 ? argv[1] : "");
   return failures ? 1 : 0;
}
