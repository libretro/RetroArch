/* The Win32 screen windows as the displays change: each live one is
 * marked unsettled, so Windows' own moves are not saved as the user's,
 * and placed again at the next poll - a fullscreen one covering its
 * rotated or resized monitor - except a maximised one, which Windows
 * keeps filling its monitor, and a closed or destroyed one. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>

#define RETRO_VIDEO_VIEWS_MAX 8
typedef int64_t retro_time_t;
typedef void *HWND;
typedef int BOOL;

typedef struct
{
   retro_time_t settle;
   bool closed;
} video_window_common_t;

typedef struct
{
   video_window_common_t common;
   HWND hwnd;
   bool apply;
   bool destroyed;
   bool zoomed;
} win32_video_window_t;

static win32_video_window_t *win32_video_windows[RETRO_VIDEO_VIEWS_MAX];
static win32_video_window_t windows[RETRO_VIDEO_VIEWS_MAX];

static retro_time_t cpu_features_get_time_usec(void) { return 1000; }
static void video_window_unsettled(video_window_common_t *w,
      retro_time_t now)
{
   w->settle = now + 500;
}
static BOOL IsZoomed(HWND hwnd)
{
   return ((win32_video_window_t*)hwnd)->zoomed;
}

#include "unsettled.inc"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
   fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
   unsigned i;
   memset(windows, 0, sizeof(windows));
   for (i = 1; i < 6; i++)
   {
      windows[i].hwnd        = &windows[i];
      win32_video_windows[i] = &windows[i];
   }
   windows[2].zoomed        = true;
   windows[3].common.closed = true;
   windows[4].destroyed     = true;

   win32_video_windows_unsettled();

   CHECK(windows[1].apply && windows[1].common.settle == 1500);
   /* Maximised: unsettled, not placed again */
   CHECK(!windows[2].apply && windows[2].common.settle == 1500);
   /* Closed: neither */
   CHECK(!windows[3].apply && !windows[3].common.settle);
   /* Its window gone: unsettled, nothing to place */
   CHECK(!windows[4].apply && windows[4].common.settle == 1500);
   CHECK(windows[5].apply);
   /* Ids with no window, and the main window's, untouched */
   CHECK(!windows[0].apply && !windows[6].apply && !windows[7].apply);

   if (failures)
   {
      fprintf(stderr, "display_change: %d failed\n", failures);
      return 1;
   }
   printf("display_change: ok\n");
   return 0;
}
