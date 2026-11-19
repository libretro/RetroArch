/* The Win32 contexts' native-window lifecycle for video_screens_test.c,
 * and the native table a Direct3D driver uses without a context;
 * #included there. */
#ifdef NATIVE_WIN32
#include <imm.h>
#include <encodings/utf.h>

#define NATIVE_W32_STYLE (WS_OVERLAPPEDWINDOW | WS_CLIPSIBLINGS \
      | WS_CLIPCHILDREN)

static bool native_w32_ident(const char *ident)
{
   return    strcmp(ident, "wgl") == 0
          || strcmp(ident, "vk_w") == 0
          || strcmp(ident, "d3d") == 0;
}

/* The window's handle, which a Vulkan context's surface points at */
static HWND native_w32_window(const video_window_native_t *window)
{
   return window->state
      ? ((const win32_video_window_t*)window->state)->hwnd : NULL;
}

/* The run loop's pump, which is the only one a window has when video
 * is not threaded */
static void native_w32_pump(void *data)
{
   ui_companion_win32.application->process_events();
}

/* What stands in for a Direct3D driver: the real main window, made the
 * way D3D11 and D3D12 make theirs (the D3D family, tagged so that it is
 * kept across the restart), no device and no swap chain. The owner is
 * a byte standing in for the driver's video data. */
static gfx_ctx_driver_t native_w32_d3d;
static char native_w32_d3d_owner;

static bool native_w32_d3d_set_video_mode(void *data, unsigned dims,
      bool fullscreen)
{
   return win32_set_video_mode(data, dims, fullscreen);
}

/* As the drivers' free does: the windows first, then the main window */
static void native_w32_d3d_destroy(void *data)
{
   win32_video_windows_free(data, win32_video_window_driver.destroy);
   if (!win32_window_keep())
   {
      win32_monitor_from_window();
      win32_destroy_window();
   }
}

static const gfx_ctx_driver_t *native_w32_d3d_init(void **data)
{
   WNDCLASSEX wndclass;
   memset(&wndclass, 0, sizeof(wndclass));
   win32_window_reset();
   win32_monitor_init();
   wndclass.lpfnWndProc = win32_window_proc;
   win32_window_proc_setup(WIN32_WINDOW_D3D);
   win32_window_tag("video_screens_test");
   if (!win32_window_init(&wndclass, true, NULL))
      return NULL;
   memset(&native_w32_d3d, 0, sizeof(native_w32_d3d));
   native_w32_d3d.ident          = "d3d";
   native_w32_d3d.set_video_mode = native_w32_d3d_set_video_mode;
   native_w32_d3d.check_window   = win32_check_window;
   native_w32_d3d.has_focus      = win32_has_focus;
   native_w32_d3d.destroy        = native_w32_d3d_destroy;
   native_w32_d3d.windows        = &win32_video_window_driver;
   *data                         = &native_w32_d3d_owner;
   return &native_w32_d3d;
}

/* The main window's state, which a secondary must leave alone */
typedef struct
{
   HWND hwnd;
   RECT rect;
   LONG_PTR style;
   LONG_PTR proc;
   unsigned resize_w;
   unsigned resize_h;
} native_w32_main_t;

static void native_w32_main_get(native_w32_main_t *main_state)
{
   memset(main_state, 0, sizeof(*main_state));
   main_state->hwnd     = main_window.hwnd;
   GetWindowRect(main_window.hwnd, &main_state->rect);
   main_state->style    = GetWindowLongPtr(main_window.hwnd, GWL_STYLE);
   main_state->proc     = GetWindowLongPtr(main_window.hwnd, GWLP_WNDPROC);
   main_state->resize_w = g_win32_resize_width;
   main_state->resize_h = g_win32_resize_height;
}

static bool native_w32_main_intact(const native_w32_main_t *was)
{
   native_w32_main_t now;
   native_w32_main_get(&now);
   return    now.hwnd && now.hwnd == was->hwnd
          && IsWindow(now.hwnd) && (now.style & WS_VISIBLE)
          && EqualRect(&now.rect, &was->rect)
          && now.style    == was->style
          && now.proc     == was->proc
          && now.resize_w == was->resize_w
          && now.resize_h == was->resize_h
          && video_driver_window_get() == (uintptr_t)now.hwnd
          && !(win32_get_flags() & WIN32_CMN_FLAG_QUIT);
}

typedef struct
{
   HMONITOR handle;
   RECT rect;
   RECT work;
} native_w32_monitor_t;

typedef struct
{
   native_w32_monitor_t *out;
   unsigned capacity;
   unsigned count;
} native_w32_monitors_t;

static BOOL CALLBACK native_w32_monitor(HMONITOR handle, HDC dc,
      LPRECT rect, LPARAM data)
{
   MONITORINFO info;
   native_w32_monitors_t *list = (native_w32_monitors_t*)data;
   if (list->count >= list->capacity)
      return FALSE;
   memset(&info, 0, sizeof(info));
   info.cbSize = sizeof(info);
   CHECK(GetMonitorInfo(handle, &info));
   list->out[list->count].handle = handle;
   list->out[list->count].rect   = info.rcMonitor;
   list->out[list->count].work   = info.rcWork;
   list->count++;
   return TRUE;
}

/* In EnumDisplayMonitors' order: monitor N is entry N - 1 */
static unsigned native_w32_monitors(native_w32_monitor_t *out,
      unsigned capacity)
{
   native_w32_monitors_t list;
   list.out      = out;
   list.capacity = capacity;
   list.count    = 0;
   EnumDisplayMonitors(NULL, NULL, native_w32_monitor, (LPARAM)&list);
   return list.count;
}

static const native_w32_monitor_t *native_w32_monitor_of(
      const native_w32_monitor_t *monitors, unsigned count, HMONITOR handle)
{
   unsigned i;
   for (i = 0; i < count; i++)
      if (monitors[i].handle == handle)
         return &monitors[i];
   return &monitors[0];
}

/* The main window of the lifetime last checked */
static HWND native_w32_main_last;

/* What the screens' Display setting keys @handle by: its connector
 * where Windows says, else its GDI device */
static void native_w32_monitor_name(HMONITOR handle, char *name,
      size_t name_len, char *model, size_t model_len)
{
   MONITORINFOEX info;
   video_window_display_t display;
   memset(&info, 0, sizeof(info));
   memset(&display, 0, sizeof(display));
   info.cbSize = sizeof(info);
   CHECK(GetMonitorInfo(handle, (LPMONITORINFO)&info));
   strlcpy(display.name, info.szDevice, sizeof(display.name));
   win32_display_config_connectors(&display, 1);
   strlcpy(name, display.name, name_len);
   strlcpy(model, display.model, model_len);
}

/* "DP-1", or a GDI device "\\.\DISPLAY1" */
static bool native_w32_name_ok(const char *name)
{
   const char *s = name;
   if (strncmp(name, "\\\\.\\DISPLAY", 11) == 0)
      return name[11] >= '1' && name[11] <= '9';
   while ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z'))
      s++;
   if (s == name || *s++ != '-' || *s < '1' || *s > '9')
      return false;
   while (*s >= '0' && *s <= '9')
      s++;
   return *s == '\0';
}

/* The published list is EnumDisplayMonitors' monitors in order, the
 * main window's the one it is on now */
static bool native_w32_monitors_match(const native_w32_monitor_t *monitors,
      unsigned want, const video_window_display_t *got, unsigned n)
{
   unsigned i;
   unsigned owned = 0;
   HMONITOR own   = MonitorFromWindow(main_window.hwnd,
         MONITOR_DEFAULTTONEAREST);
   if (n != want)
      return false;
   for (i = 0; i < n; i++)
   {
      char name[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
      char model[VIDEO_WINDOW_DISPLAY_MODEL_SIZE];
      const RECT *rect = &monitors[i].rect;
      native_w32_monitor_name(monitors[i].handle, name, sizeof(name),
            model, sizeof(model));
      if (     got[i].ordinal != i + 1
            || got[i].dims != VIDEO_SCALE_PACK(rect->right - rect->left,
               rect->bottom - rect->top)
            || got[i].own != (monitors[i].handle == own)
            || !string_is_equal(got[i].name, name)
            || !string_is_equal(got[i].model, model))
         return false;
      if (got[i].own)
         owned++;
   }
   return owned == 1;
}

/* Reads the list as the app thread does, pumping until it matches */
static unsigned native_w32_monitors_wait(const gfx_ctx_driver_t *ctx,
      void *data, const video_window_request_t *request,
      const native_w32_monitor_t *monitors, unsigned want,
      video_window_display_t *got)
{
   retro_time_t deadline = cpu_features_get_time_usec() + 3000000;
   unsigned n;
   for (;;)
   {
      n = window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX);
      if (native_w32_monitors_match(monitors, want, got, n))
         return n;
      if (cpu_features_get_time_usec() > deadline)
         break;
      if (request)
         native_window_drain(ctx, data, request);
      else
      {
         unsigned dims = VIDEO_SCALE_PACK(640, 480);
         bool quit     = false;
         bool resize   = false;
         native_w32_pump(data);
         ctx->check_window(data, &quit, &resize, &dims);
      }
      retro_sleep(2);
   }
   fprintf(stderr, "native win32: %u monitor(s) published for %u\n",
         n, want);
   CHECK(!"published monitors");
   return n;
}

/* The monitors as the screens' Display setting lists them, republished
 * when one changes or the main window goes to another, and only then */
static void native_w32_monitors_check(const gfx_ctx_driver_t *ctx,
      void *data, const video_window_request_t *request)
{
   native_w32_monitor_t monitors[VIDEO_WINDOW_DISPLAYS_MAX];
   video_window_display_t got[VIDEO_WINDOW_DISPLAYS_MAX];
   video_window_display_t nosuch;
   RECT was;
   unsigned i, n, restore, retry;
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned want = native_w32_monitors(monitors, VIDEO_WINDOW_DISPLAYS_MAX);
   int from      = -1;
   n = native_w32_monitors_wait(ctx, data, request, monitors, want, got);
   for (i = 0; i < n; i++)
   {
      char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
      CHECK(got[i].valid && got[i].on && got[i].physical && got[i].monitor);
      CHECK(native_w32_name_ok(got[i].name));
      if (got[i].own)
         from = (int)i;
      video_windows_display_key(got, i, key, sizeof(key));
      fprintf(stderr, "native win32: monitor %u \"%s\" model \"%s\","
            " %s%s\n", got[i].ordinal, key, got[i].model,
            strncmp(got[i].name, "\\\\.\\", 4) == 0
            ? "GDI device name" : "DisplayConfig connector",
            got[i].own ? ", main window" : "");
      CHECK(key[0] != '\0');
   }
   memset(&nosuch, 0, sizeof(nosuch));
   strlcpy(nosuch.name, "\\\\.\\NOSUCH", sizeof(nosuch.name));
   win32_display_config_connectors(&nosuch, 1);
   CHECK(string_is_equal(nosuch.name, "\\\\.\\NOSUCH") && !*nosuch.model);

   /* Moved within its monitor, and a display change that changes
    * nothing: nothing is republished */
   window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX);
   restore = video_st->windows_restore;
   retry   = video_st->windows_retry;
   GetWindowRect(main_window.hwnd, &was);
   SetWindowPos(main_window.hwnd, NULL, was.left + 8, was.top + 8, 0, 0,
         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
   native_window_settle(ctx, data, request, 50000);
   SendMessage(main_window.hwnd, WM_DISPLAYCHANGE, 32,
         MAKELPARAM(monitors[0].rect.right - monitors[0].rect.left,
            monitors[0].rect.bottom - monitors[0].rect.top));
   SetWindowPos(main_window.hwnd, NULL, was.left, was.top,
         was.right - was.left, was.bottom - was.top,
         SWP_NOZORDER | SWP_NOACTIVATE);
   native_window_settle(ctx, data, request, 50000);
   window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX);
   CHECK(video_st->windows_retry == retry);

   /* The main window's monitor follows it */
   if (n >= 2 && from >= 0)
   {
      unsigned to = from ? 0 : 1;
      SetWindowPos(main_window.hwnd, NULL, monitors[to].work.left + 40,
            monitors[to].work.top + 40, 0, 0,
            SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      native_w32_monitors_wait(ctx, data, request, monitors, want, got);
      CHECK(got[to].own);
      CHECK(video_st->windows_retry != retry);
      CHECK(video_st->windows_restore == restore);
      SetWindowPos(main_window.hwnd, NULL, was.left, was.top, 0, 0,
            SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      native_w32_monitors_wait(ctx, data, request, monitors, want, got);
      CHECK(got[from].own);
   }
   else
      fprintf(stderr, "native win32: the main window going to another"
            " monitor not checked\n");
}

/* The client area in screen coordinates */
static RECT native_w32_client(HWND hwnd)
{
   RECT rect;
   POINT origin;
   origin.x = 0;
   origin.y = 0;
   memset(&rect, 0, sizeof(rect));
   GetClientRect(hwnd, &rect);
   ClientToScreen(hwnd, &origin);
   OffsetRect(&rect, origin.x, origin.y);
   return rect;
}

/* Where a window with saved client bounds x,y w*h belongs on a monitor
 * with work area 'work': its frame moved onto the work area, or centred
 * on it when the bounds are automatic or not on it at all, and no
 * bigger than it. */
static RECT native_w32_expect(const RECT *work, int x, int y,
      unsigned w, unsigned h, bool automatic)
{
   RECT frame, inter, out;
   int left, top, right, bottom, fw, fh;
   frame.left   = x;
   frame.top    = y;
   frame.right  = x + (int)w;
   frame.bottom = y + (int)h;
   AdjustWindowRectEx(&frame, NATIVE_W32_STYLE, FALSE, 0);
   left   = x - frame.left;
   top    = y - frame.top;
   right  = frame.right  - (x + (int)w);
   bottom = frame.bottom - (y + (int)h);
   fw     = frame.right  - frame.left;
   fh     = frame.bottom - frame.top;
   if (fw > work->right - work->left)
      fw = work->right - work->left;
   if (fh > work->bottom - work->top)
      fh = work->bottom - work->top;
   if (automatic || !IntersectRect(&inter, &frame, work))
   {
      frame.left = work->left + (work->right  - work->left - fw) / 2;
      frame.top  = work->top  + (work->bottom - work->top  - fh) / 2;
   }
   else
   {
      if (frame.left < work->left)
         frame.left = work->left;
      if (frame.top < work->top)
         frame.top  = work->top;
      if (frame.left + fw > work->right)
         frame.left = work->right - fw;
      if (frame.top + fh > work->bottom)
         frame.top  = work->bottom - fh;
   }
   out.left   = frame.left + left;
   out.top    = frame.top  + top;
   out.right  = frame.left + fw - right;
   out.bottom = frame.top  + fh - bottom;
   return out;
}

/* Pumps until the client area is 'want', anywhere with an empty one,
 * and the record and the last geometry event say so too. */
static void native_w32_wait_rect(const gfx_ctx_driver_t *ctx, void *data,
      const video_window_request_t *request,
      const video_window_native_t *window, RECT want)
{
   RECT rect;
   bool anywhere         = IsRectEmpty(&want);
   retro_time_t deadline = cpu_features_get_time_usec() + 3000000;
   for (;;)
   {
      native_window_drain(ctx, data, request);
      rect = native_w32_client(native_w32_window(window));
      if (anywhere)
         want = rect;
      if (     EqualRect(&rect, &want)
            && window->dims == VIDEO_SCALE_PACK(rect.right - rect.left,
               rect.bottom - rect.top)
            && native_window_pos == VIDEO_POS_PACK(rect.left, rect.top))
         return;
      if (cpu_features_get_time_usec() > deadline)
         break;
      retro_sleep(2);
   }
   fprintf(stderr, "native window: at %ld,%ld %ldx%ld (event %d,%d), "
         "wanted %ld,%ld %ldx%ld\n", (long)rect.left, (long)rect.top,
         (long)(rect.right - rect.left), (long)(rect.bottom - rect.top),
         VIDEO_POS_X(native_window_pos), VIDEO_POS_Y(native_window_pos),
         (long)want.left, (long)want.top, (long)(want.right - want.left),
         (long)(want.bottom - want.top));
   CHECK(!"window bounds");
}

static bool native_w32_fullscreen_style(HWND hwnd)
{
   LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
   return (style & WS_POPUP) && !(style & WS_CAPTION);
}

/* Top-level windows titled for 'request', in any class */
static unsigned native_w32_titled(const video_window_request_t *request)
{
   char want[64];
   wchar_t *wide;
   HWND hwnd      = NULL;
   unsigned found = 0;
   video_window_title(request, want, sizeof(want));
   wide = utf8_to_utf16_string_alloc(want);
   CHECK(wide);
   while (wide && (hwnd = FindWindowExW(NULL, hwnd, NULL, wide)))
      found++;
   free(wide);
   return found;
}

/* The titles as Windows has them, in UTF-8 */
static void native_w32_titles(HWND primary, HWND win,
      const video_window_request_t *request)
{
   wchar_t wide[128];
   char title[384], main_title[384];
   title[0] = main_title[0] = '\0';
   wide[0]  = 0;
   GetWindowTextW(win, wide, 128);
   utf16_to_char_string((const uint16_t*)wide, title, sizeof(title));
   wide[0]  = 0;
   GetWindowTextW(primary, wide, 128);
   utf16_to_char_string((const uint16_t*)wide, main_title,
         sizeof(main_title));
   native_window_titles(title, main_title, request);
}

/* The secondaries' class, as the first window had it */
static char native_w32_class[64];

/* The retry count when a main window was kept: taking it back must
 * publish nothing */
static bool native_w32_kept;
static unsigned native_w32_kept_retry;

/* Once the context is gone: no window left, and no class either. A
 * main window kept for the next driver keeps its monitors up. */
static void native_w32_torn_down(const video_window_request_t *request)
{
   WNDCLASSEX has;
   native_w32_monitor_t monitors[VIDEO_WINDOW_DISPLAYS_MAX];
   video_window_display_t got[VIDEO_WINDOW_DISPLAYS_MAX];
   unsigned n = window_test_displays(got,
         VIDEO_WINDOW_DISPLAYS_MAX);
   has.cbSize = sizeof(has);
   CHECK(native_w32_titled(request) == 0);
   CHECK(*native_w32_class);
   CHECK(!GetClassInfoEx(GetModuleHandle(NULL), native_w32_class, &has));
   if (native_w32_main_last && IsWindow(native_w32_main_last))
   {
      CHECK(n == native_w32_monitors(monitors, VIDEO_WINDOW_DISPLAYS_MAX));
      native_w32_kept         = true;
      native_w32_kept_retry   = video_state_get_ptr()->windows_retry;
   }
   else
      CHECK(n == 0);
}

#ifdef HAVE_THREADS
typedef struct
{
   const gfx_ctx_driver_t *ctx;
   void *data;
   video_window_request_t request;
   video_window_native_t window;
   bool created;
} native_w32_elsewhere_t;

static void native_w32_create_elsewhere(void *arg)
{
   native_w32_elsewhere_t *task = (native_w32_elsewhere_t*)arg;
   task->created = task->ctx->windows->create(task->data, &task->request,
         &task->window);
}
#endif

#ifdef NATIVE_WGL
/* A secondary whose device context fails fails its window, which is
 * then replaced. Its DC is swapped for one already deleted: a present
 * cannot swap it, and a bind cannot make the context current on it.
 * Each gives CLOSE, with the main window's DC, context and interval
 * back after. */
static void native_wgl_failures(const gfx_ctx_driver_t *ctx, void *data,
      video_window_request_t *request, video_window_native_t *window)
{
   typedef BOOL (WINAPI *set_interval_t)(int);
   typedef int (WINAPI *get_interval_t)(void);
   unsigned i;
   HDC primary   = wglGetCurrentDC();
   HGLRC context = wglGetCurrentContext();
   HDC bad       = CreateCompatibleDC(NULL);
   set_interval_t set_interval = (set_interval_t)
      wglGetProcAddress("wglSwapIntervalEXT");
   get_interval_t get_interval = (get_interval_t)
      wglGetProcAddress("wglGetSwapIntervalEXT");
   CHECK(bad != NULL);
   CHECK(DeleteDC(bad));
   for (i = 0; bad && i < 2; i++)
   {
      win32_video_window_t *state = (win32_video_window_t*)window->state;
      HDC good                    = state->hdc;
      CHECK(window->presentable);
      if (i && set_interval && get_interval)
      {
         /* After a good bind, the main window's interval at the
          * secondary's 0, as a driver with one per context leaves it */
         CHECK(ctx->windows->bind_gl(data, window));
         CHECK(wglMakeCurrent(primary, context));
         set_interval(0);
      }
      state->hdc                  = bad;
      if (!i)
         CHECK(!ctx->windows->present_gl(data, window));
      else
         CHECK(!ctx->windows->bind_gl(data, window));
      state->hdc                  = good;
      CHECK(!i || !get_interval || get_interval() == 1);
      native_window_wait(ctx, data, request, window, NATIVE_EVENT(CLOSE), 0);
      CHECK(!native_window_closed_user);
      CHECK(!window->presentable);
      CHECK(!ctx->windows->bind_gl(data, window));
      CHECK(wglGetCurrentDC() == primary);
      CHECK(wglGetCurrentContext() == context);
      ctx->windows->destroy(data, window);
      request->generation = video_driver_window_generation();
      CHECK(ctx->windows->create(data, request, window));
      native_window_wait(ctx, data, request, window,
            NATIVE_EVENT(RESUME), 0);
   }
}
#endif

/* A drag of a secondary is a modal loop, as a drag of the main window
 * is; a secondary destroyed mid-drag leaves the bookkeeping so that
 * the main window's next drag counts again. */
static void native_w32_sizemove(const gfx_ctx_driver_t *ctx, void *data,
      video_window_request_t *request, video_window_native_t *window)
{
   HWND secondary = native_w32_window(window);
   HWND primary   = main_window.hwnd;
   CHECK(!video_driver_is_threaded());
   CHECK(!win32_message_modal_active());
   SendMessage(secondary, WM_ENTERSIZEMOVE, 0, 0);
   CHECK(win32_message_modal_active());
   SendMessage(secondary, WM_EXITSIZEMOVE, 0, 0);
   CHECK(!win32_message_modal_active());

   SendMessage(secondary, WM_ENTERSIZEMOVE, 0, 0);
   ctx->windows->destroy(data, window);
   CHECK(!IsWindow(secondary));
   CHECK(!win32_message_modal_active());
   SendMessage(primary, WM_ENTERSIZEMOVE, 0, 0);
   CHECK(win32_message_modal_active());
   SendMessage(primary, WM_EXITSIZEMOVE, 0, 0);
   CHECK(!win32_message_modal_active());

   request->generation = video_driver_window_generation();
   CHECK(ctx->windows->create(data, request, window));
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);
}

/* A destroyed secondary's freed state, behind a guard page */
typedef struct
{
   ULONG_PTR from;
   ULONG_PTR to;
   ULONG_PTR first_page;
   ULONG_PTR end_page;
   DWORD protect;
   bool watched;
   bool stepping;
   bool read;
} native_w32_freed_t;

static native_w32_freed_t native_w32_freed;

static LONG CALLBACK native_w32_guard(EXCEPTION_POINTERS *info)
{
   const EXCEPTION_RECORD *record = info->ExceptionRecord;
   ULONG_PTR at;
   DWORD was;
   /* Past an access elsewhere on its pages (the pump's own TLS block
    * can share one): guarded again */
   if (     record->ExceptionCode == STATUS_SINGLE_STEP
         && native_w32_freed.stepping)
   {
      native_w32_freed.stepping = false;
      if (native_w32_freed.watched)
         VirtualProtect((void*)native_w32_freed.from,
               sizeof(win32_video_window_t), PAGE_READWRITE | PAGE_GUARD,
               &was);
      return EXCEPTION_CONTINUE_EXECUTION;
   }
   if (     !native_w32_freed.watched
         || record->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION
         || record->NumberParameters < 2)
      return EXCEPTION_CONTINUE_SEARCH;
   at = record->ExceptionInformation[1];
   if (at < native_w32_freed.first_page || at >= native_w32_freed.end_page)
      return EXCEPTION_CONTINUE_SEARCH;
   if (at >= native_w32_freed.from && at < native_w32_freed.to)
      native_w32_freed.read = true;
#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) \
      || defined(_M_X64)
   else
   {
      info->ContextRecord->EFlags |= 0x100; /* trap flag */
      native_w32_freed.stepping   = true;
   }
#endif
   return EXCEPTION_CONTINUE_EXECUTION;
}

static void native_w32_watch(const void *state)
{
   SYSTEM_INFO system;
   ULONG_PTR mask;
   GetSystemInfo(&system);
   mask                        = (ULONG_PTR)system.dwPageSize - 1;
   native_w32_freed.from       = (ULONG_PTR)state;
   native_w32_freed.to         = native_w32_freed.from
      + sizeof(win32_video_window_t);
   native_w32_freed.first_page = native_w32_freed.from & ~mask;
   native_w32_freed.end_page   = (native_w32_freed.to + mask) & ~mask;
   native_w32_freed.read       = false;
   /* pages the heap gave back fault on a read anyway */
   native_w32_freed.watched    = VirtualProtect((void*)native_w32_freed.from,
         sizeof(win32_video_window_t), PAGE_READWRITE | PAGE_GUARD,
         &native_w32_freed.protect) != 0;
}

static void native_w32_unwatch(void)
{
   DWORD was;
   if (!native_w32_freed.watched)
      return;
   VirtualProtect((void*)native_w32_freed.from, sizeof(win32_video_window_t),
         native_w32_freed.protect, &was);
   native_w32_freed.watched = false;
}

static bool native_w32_next(void)
{
   MSG msg;
   native_w32_unwatch();
   if (!PeekMessage(&msg, NULL, 0, 0, PM_REMOVE))
      return false;
   TranslateMessage(&msg);
   DispatchMessage(&msg);
   return true;
}

/* Under the run loop's pump, a secondary's drag yields to the frame,
 * which can destroy the window before the drag resumes; the window
 * procedure then must not read the state that destroy freed. Watched
 * until the pump next asks for a message. */
static void native_w32_sizemove_pumped(const gfx_ctx_driver_t *ctx,
      void *data, video_window_request_t *request,
      video_window_native_t *window)
{
   HWND secondary = native_w32_window(window);
   const void *state;
   void *handler;
   if (!win32_message_pump(native_w32_next))
   {
      printf("UNAVAILABLE: no message fiber; a drag under the pump is "
            "not checked\n");
      return;
   }
   PostMessage(secondary, WM_ENTERSIZEMOVE, 0, 0);
   CHECK(win32_message_pump(native_w32_next));
   CHECK(win32_message_modal_active());
   state = window->state;
   ctx->windows->destroy(data, window);
   CHECK(!IsWindow(secondary));
   CHECK(!win32_message_modal_active());
   handler = AddVectoredExceptionHandler(1, native_w32_guard);
   CHECK(handler != NULL);
   native_w32_watch(state);
   CHECK(win32_message_pump(native_w32_next));
   native_w32_unwatch();
   if (handler)
      RemoveVectoredExceptionHandler(handler);
   CHECK(!native_w32_freed.read);
   SendMessage(main_window.hwnd, WM_ENTERSIZEMOVE, 0, 0);
   CHECK(win32_message_modal_active());
   SendMessage(main_window.hwnd, WM_EXITSIZEMOVE, 0, 0);
   CHECK(!win32_message_modal_active());

   request->generation = video_driver_window_generation();
   CHECK(ctx->windows->create(data, request, window));
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);
}

/* Screen 1's window made anew from 'request', of a new generation */
static HWND native_w32_remake(const gfx_ctx_driver_t *ctx, void *data,
      video_window_request_t *request, video_window_native_t *window)
{
   ctx->windows->destroy(data, window);
   request->generation = video_driver_window_generation();
   CHECK(ctx->windows->create(data, request, window));
   return native_w32_window(window);
}

/* The client area put at x,y w*h from outside the backend, as the user
 * puts it */
static void native_w32_move(HWND hwnd, int x, int y, unsigned w,
      unsigned h)
{
   RECT rect;
   rect.left   = x;
   rect.top    = y;
   rect.right  = x + (int)w;
   rect.bottom = y + (int)h;
   AdjustWindowRectEx(&rect, (DWORD)GetWindowLongPtr(hwnd, GWL_STYLE),
         FALSE, 0);
   SetWindowPos(hwnd, NULL, rect.left, rect.top, rect.right - rect.left,
         rect.bottom - rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

/* GEOMETRY saves where the user left a window: a move or a resize, but
 * nothing while it is maximised, minimised or fullscreen, nor at once
 * after it was made. Leaves a window of 'request' up. */
static void native_w32_saves(const gfx_ctx_driver_t *ctx, void *data,
      video_window_request_t *request, video_window_native_t *window,
      const RECT *work)
{
   static bool done;
   video_window_request_t r;
   RECT rect;
   HWND win;
   win32_video_window_t *state;
   unsigned saves;
   unsigned saved_pos  = VIDEO_POS_PACK(work->left + 260, work->top + 170);
   unsigned saved_dims = VIDEO_SCALE_PACK(400, 300);
   int x               = work->left;
   int y               = work->top;

   if (done)
      return;
   done                  = true;
   r                     = *request;
   r.settings.monitor    = 0;
   r.settings.fullscreen = false;
   r.settings.pos        = VIDEO_POS_PACK(x + 200, y + 150);
   r.settings.dims       = VIDEO_SCALE_PACK(400, 300);
   r.settings.pos_set    = true;
   win   = native_w32_remake(ctx, data, &r, window);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   saves = native_window_saves;
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   CHECK(native_window_saves == saves);

   /* A drag */
   native_w32_move(win, x + 260, y + 170, 400, 300);
   native_window_settle(ctx, data, &r, 200000);
   CHECK(native_window_saves == saves + 1);
   CHECK(native_window_saved.save_moved);
   CHECK(native_window_saved.save_pos == VIDEO_POS_PACK(x + 260, y + 170));
   CHECK(native_window_saved.save_dims == VIDEO_SCALE_PACK(400, 300));
   if (native_window_saved.save_moved)
   {
      saved_pos  = native_window_saved.save_pos;
      saved_dims = native_window_saved.save_dims;
   }
   saves = native_window_saves;

   /* A resize in place: the size alone, once */
   native_w32_move(win, x + 260, y + 170, 420, 310);
   native_window_settle(ctx, data, &r, 200000);
   CHECK(native_window_saves == saves + 1);
   CHECK(!native_window_saved.save_moved);
   CHECK(native_window_saved.save_dims == VIDEO_SCALE_PACK(420, 310));
   saves = native_window_saves;

   /* Maximised and back: nothing */
   ShowWindow(win, SW_MAXIMIZE);
   CHECK(IsZoomed(win));
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(GEOMETRY), 0);
   CHECK(native_window_saves == saves);
   native_window_settle(ctx, data, &r, 200000);
   fprintf(stderr, "native win32: maximised %s after a pump\n",
         IsZoomed(win) ? "still" : "no longer");
   ShowWindow(win, SW_RESTORE);
   native_window_settle(ctx, data, &r, 200000);
   CHECK(native_window_saves == saves);
   rect.left   = x + 260;
   rect.top    = y + 170;
   rect.right  = rect.left + 420;
   rect.bottom = rect.top  + 310;
   native_w32_wait_rect(ctx, data, &r, window, rect);

   /* Minimised and back: nothing */
   ShowWindow(win, SW_MINIMIZE);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(SUSPEND), 0);
   ShowWindow(win, SW_RESTORE);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   native_window_settle(ctx, data, &r, 200000);
   CHECK(native_window_saves == saves);

   /* Fullscreen, moved: nothing */
   r.settings.fullscreen = true;
   win = native_w32_remake(ctx, data, &r, window);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_move(win, x + 100, y + 100, 300, 200);
   native_window_settle(ctx, data, &r, 300000);
   CHECK(native_window_saves == saves);
   r.settings.fullscreen = false;

   /* Moved at once after it was made */
   win = native_w32_remake(ctx, data, &r, window);
   native_w32_move(win, x + 240, y + 190, 400, 300);
   native_window_settle(ctx, data, &r, 600000);
   CHECK(native_window_saves == saves);

   /* Saved bounds make the window they were saved from, and it reports
    * them */
   r.settings.pos  = saved_pos;
   r.settings.dims = saved_dims;
   win  = native_w32_remake(ctx, data, &r, window);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   rect = native_w32_client(win);
   if (     VIDEO_POS_PACK(rect.left, rect.top) != saved_pos
         || VIDEO_SCALE_PACK(rect.right - rect.left,
            rect.bottom - rect.top) != saved_dims)
      fprintf(stderr, "native win32: remade at %ld,%ld %ldx%ld from %d,%d"
            " %ux%u\n", (long)rect.left, (long)rect.top,
            (long)(rect.right - rect.left), (long)(rect.bottom - rect.top),
            VIDEO_POS_X(saved_pos), VIDEO_POS_Y(saved_pos),
            VIDEO_SCALE_W(saved_dims), VIDEO_SCALE_H(saved_dims));
   CHECK(VIDEO_POS_PACK(rect.left, rect.top) == saved_pos);
   CHECK(VIDEO_SCALE_PACK(rect.right - rect.left, rect.bottom - rect.top)
         == saved_dims);
   state = (win32_video_window_t*)window->state;
   CHECK(state && state->common.pos == saved_pos);
   CHECK(window->dims == saved_dims);
   CHECK(native_window_saves == saves);

   /* Moved as the displays change, as Windows moves it: nothing, until
    * it has settled again */
   GetWindowRect(main_window.hwnd, &rect);
   SendMessage(main_window.hwnd, WM_DISPLAYCHANGE, 32,
         MAKELPARAM(1920, 1080));
   SetWindowPos(main_window.hwnd, NULL, rect.left, rect.top,
         rect.right - rect.left, rect.bottom - rect.top,
         SWP_NOZORDER | SWP_NOACTIVATE);
   native_w32_move(win, x + 280, y + 180, VIDEO_SCALE_W(saved_dims),
         VIDEO_SCALE_H(saved_dims));
   native_window_settle(ctx, data, &r, 200000);
   CHECK(native_window_saves == saves);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC);
   native_w32_move(win, x + 300, y + 200, VIDEO_SCALE_W(saved_dims),
         VIDEO_SCALE_H(saved_dims));
   native_window_settle(ctx, data, &r, 200000);
   CHECK(native_window_saves == saves + 1);
   CHECK(native_window_saved.save_pos == VIDEO_POS_PACK(x + 300, y + 200));

   native_w32_remake(ctx, data, request, window);
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);
}

/* Nothing saved since '*saves', else what was; counts on from there */
static void native_w32_no_save(const char *what, unsigned *saves)
{
   if (native_window_saves != *saves)
      fprintf(stderr, "native win32: %s saved %u, the last %d,%d %ux%u\n",
            what, native_window_saves - *saves,
            VIDEO_POS_X(native_window_saved.save_pos),
            VIDEO_POS_Y(native_window_saved.save_pos),
            VIDEO_SCALE_W(native_window_saved.save_dims),
            VIDEO_SCALE_H(native_window_saved.save_dims));
   CHECK(native_window_saves == *saves);
   *saves = native_window_saves;
}

/* The client area at x,y w*h */
static RECT native_w32_rect(int x, int y, unsigned w, unsigned h)
{
   RECT rect;
   rect.left   = x;
   rect.top    = y;
   rect.right  = x + (int)w;
   rect.bottom = y + (int)h;
   return rect;
}

/* Made with its client area at 'want' */
static void native_w32_made_at(HWND win, RECT want)
{
   RECT made = native_w32_client(win);
   if (!EqualRect(&made, &want))
      fprintf(stderr, "native win32: made at %ld,%ld %ldx%ld, wanted "
            "%ld,%ld %ldx%ld\n", (long)made.left, (long)made.top,
            (long)(made.right - made.left), (long)(made.bottom - made.top),
            (long)want.left, (long)want.top,
            (long)(want.right - want.left), (long)(want.bottom - want.top));
   CHECK(EqualRect(&made, &want));
}

/* Fullscreen on and off through update(): it fills the monitor, comes
 * back at 'windowed', and none of it is a move of the user's */
static void native_w32_toggle(const gfx_ctx_driver_t *ctx, void *data,
      video_window_request_t *r, video_window_native_t *window,
      const RECT *monitor, RECT windowed)
{
   unsigned saves = native_window_saves;
   HWND win       = native_w32_window(window);

   r->settings.fullscreen = true;
   ctx->windows->update(data, window, r);
   CHECK(native_w32_fullscreen_style(win));
   native_w32_wait_rect(ctx, data, r, window, *monitor);
   native_window_settle(ctx, data, r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("fullscreen", &saves);
   r->settings.fullscreen = false;
   ctx->windows->update(data, window, r);
   CHECK(!native_w32_fullscreen_style(win));
   native_w32_wait_rect(ctx, data, r, window, windowed);
   native_window_settle(ctx, data, r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("a window again", &saves);
   native_w32_wait_rect(ctx, data, r, window, windowed);
}

/* Fullscreen through update() and a bigger size asked for while it is:
 * it still fills the monitor, then comes back with its client area
 * where it 'stood' at that size, its frame moved wholly onto the work
 * area, and none of it is the user's */
static void native_w32_grown(const gfx_ctx_driver_t *ctx, void *data,
      video_window_request_t *r, video_window_native_t *window,
      const native_w32_monitor_t *home, RECT stood)
{
   RECT frame, want;
   unsigned saves = native_window_saves;
   HWND win       = native_w32_window(window);

   r->settings.fullscreen = true;
   ctx->windows->update(data, window, r);
   CHECK(native_w32_fullscreen_style(win));
   native_w32_wait_rect(ctx, data, r, window, home->rect);
   r->settings.dims = VIDEO_SCALE_PACK(500, 360);
   ctx->windows->update(data, window, r);
   native_window_settle(ctx, data, r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_wait_rect(ctx, data, r, window, home->rect);
   native_w32_no_save("a size while fullscreen", &saves);
   r->settings.fullscreen = false;
   want = native_w32_expect(&home->work, stood.left, stood.top, 500, 360,
         false);
   ctx->windows->update(data, window, r);
   CHECK(!native_w32_fullscreen_style(win));
   native_w32_wait_rect(ctx, data, r, window, want);
   GetWindowRect(win, &frame);
   CHECK(   frame.left   >= home->work.left
         && frame.top    >= home->work.top
         && frame.right  <= home->work.right
         && frame.bottom <= home->work.bottom);
   native_window_settle(ctx, data, r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("a window again", &saves);
   native_w32_wait_rect(ctx, data, r, window, want);
}

/* An edit as the renderers hand it on. What update() puts a window at
 * is not the user's, and the same request again moves nothing. */
static void native_w32_updates(const gfx_ctx_driver_t *ctx, void *data,
      video_window_request_t *request, video_window_native_t *window,
      const native_w32_monitor_t *home, unsigned on)
{
   static bool done;
   video_window_request_t r;
   RECT made, want;
   HWND win;
   win32_video_window_t *state;
   retro_time_t settle;
   unsigned asked, saves;
   int x = home->work.left;
   int y = home->work.top;

   if (done)
      return;
   done                  = true;
   r                     = *request;
   r.settings.monitor    = 0;
   r.settings.fullscreen = false;
   r.settings.pos        = VIDEO_POS_PACK(x + 200, y + 150);
   r.settings.dims       = VIDEO_SCALE_PACK(400, 300);
   r.settings.pos_set    = true;
   win = native_w32_remake(ctx, data, &r, window);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   saves = native_window_saves;

   /* Dragged, so the next requests carry its saved bounds */
   native_w32_move(win, x + 260, y + 170, 400, 300);
   native_window_settle(ctx, data, &r, 200000);
   CHECK(native_window_saves == saves + 1);
   r.settings.pos = VIDEO_POS_PACK(x + 260, y + 170);
   want           = native_w32_rect(x + 260, y + 170, 400, 300);
   native_w32_wait_rect(ctx, data, &r, window, want);
   native_w32_toggle(ctx, data, &r, window, &home->rect, want);
   saves = native_window_saves;

   /* The X and Y rows, then the Size row */
   r.settings.pos = VIDEO_POS_PACK(x + 300, y + 200);
   want           = native_w32_rect(x + 300, y + 200, 400, 300);
   ctx->windows->update(data, window, &r);
   native_w32_wait_rect(ctx, data, &r, window, want);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("the X and Y rows", &saves);
   r.settings.dims = VIDEO_SCALE_PACK(420, 310);
   want            = native_w32_rect(x + 300, y + 200, 420, 310);
   ctx->windows->update(data, window, &r);
   native_w32_wait_rect(ctx, data, &r, window, want);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("the Size row", &saves);

   /* The same request, twice: nothing moves */
   state  = (win32_video_window_t*)window->state;
   settle = state->common.settle;
   ctx->windows->update(data, window, &r);
   ctx->windows->update(data, window, &r);
   CHECK(!state->apply);
   CHECK(state->common.settle == settle);
   CHECK(!(native_window_settle(ctx, data, &r, 200000)
         & NATIVE_EVENT(GEOMETRY)));
   native_w32_no_save("the same request", &saves);

   /* A drag not yet out when an edit comes: the edit stands */
   native_w32_move(win, x + 340, y + 220, 420, 310);
   CHECK(state->common.save_dims != 0);
   r.settings.pos = VIDEO_POS_PACK(x + 180, y + 120);
   want           = native_w32_rect(x + 180, y + 120, 420, 310);
   ctx->windows->update(data, window, &r);
   native_w32_wait_rect(ctx, data, &r, window, want);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("a drag before an edit", &saves);
   CHECK(state->common.request.settings.pos == r.settings.pos);

   /* Its own bounds back are no edit: that drag still goes out */
   native_w32_move(win, x + 360, y + 230, 420, 310);
   CHECK(state->common.save_dims != 0);
   r.settings.pos = VIDEO_POS_PACK(x + 360, y + 230);
   ctx->windows->update(data, window, &r);
   native_window_settle(ctx, data, &r, 200000);
   CHECK(native_window_saves == saves + 1);
   CHECK(native_window_saved.save_pos == r.settings.pos);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   saves = native_window_saves;

   /* Minimised: an edit is applied once restored, and placed only then */
   ShowWindow(win, SW_MINIMIZE);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(SUSPEND), 0);
   asked          = state->common.asked_pos;
   r.settings.pos = VIDEO_POS_PACK(x + 220, y + 140);
   want           = native_w32_rect(x + 220, y + 140, 420, 310);
   ctx->windows->update(data, window, &r);
   CHECK(state->apply);
   CHECK(state->common.asked_pos == asked);
   CHECK(state->common.placed_pos != r.settings.pos);
   ShowWindow(win, SW_RESTORE);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   native_w32_wait_rect(ctx, data, &r, window, want);
   CHECK(!state->apply);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("a minimised window's edit", &saves);

   /* An Auto window's first X or Y row: to no monitor, with a position */
   r.settings.monitor = on;
   r.settings.pos     = 0;
   r.settings.dims    = VIDEO_SCALE_PACK(400, 300);
   r.settings.pos_set = false;
   win  = native_w32_remake(ctx, data, &r, window);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("made Auto", &saves);
   /* Centred, not at its stale position */
   native_w32_made_at(win,
         native_w32_expect(&home->work, 0, 0, 400, 300, true));
   r.settings.monitor = 0;
   r.settings.pos     = VIDEO_POS_PACK(x + 200, y + 150);
   r.settings.pos_set = true;
   want               = native_w32_rect(x + 200, y + 150, 400, 300);
   ctx->windows->update(data, window, &r);
   native_w32_wait_rect(ctx, data, &r, window, want);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("the first X row", &saves);
   CHECK(native_w32_window(window) == win);
   state = (win32_video_window_t*)window->state;
   CHECK(!state->common.request.settings.monitor);

   /* Start on a row whose axis has its default: pos_set alone changes,
    * and the window is centred again, not left where it was moved to */
   r.settings.monitor = on;
   win = native_w32_remake(ctx, data, &r, window);
   native_w32_move(win, x + 240, y + 190, 400, 300);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   native_w32_wait_rect(ctx, data, &r, window,
         native_w32_rect(x + 240, y + 190, 400, 300));
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("placed at once", &saves);
   r.settings.pos_set = false;
   want = native_w32_expect(&home->work, 0, 0, 400, 300, true);
   ctx->windows->update(data, window, &r);
   native_w32_wait_rect(ctx, data, &r, window, want);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("Start", &saves);
   state = (win32_video_window_t*)window->state;
   CHECK(!state->common.request.settings.pos_set);

   /* Put there by update(), then a size asked for while fullscreen: it
    * comes back where it stood, at that size */
   native_w32_grown(ctx, data, &r, window, home, want);

   /* ... and from near the work area's far corner, where that size would
    * reach past it */
   r.settings.dims = VIDEO_SCALE_PACK(400, 300);
   win  = native_w32_remake(ctx, data, &r, window);
   want = native_w32_rect(home->work.right - 450, home->work.bottom - 340,
         400, 300);
   native_w32_move(win, want.left, want.top, 400, 300);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   native_w32_wait_rect(ctx, data, &r, window, want);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("placed at once", &saves);
   native_w32_grown(ctx, data, &r, window, home, want);
   saves = native_window_saves;
   r.settings.dims = VIDEO_SCALE_PACK(400, 300);

   /* Made like that, with its stale position: centred */
   win  = native_w32_remake(ctx, data, &r, window);
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   native_w32_made_at(win,
         native_w32_expect(&home->work, 0, 0, 400, 300, true));
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("made with no position", &saves);

   /* Never dragged: where it was, not centred, and it gets no bounds */
   r.settings.monitor = 0;
   r.settings.pos     = 0;
   r.settings.dims    = 0;
   r.settings.pos_set = false;
   win  = native_w32_remake(ctx, data, &r, window);
   made = native_w32_client(win);
   native_w32_move(win, x + 240, y + 190,
         (unsigned)(made.right - made.left),
         (unsigned)(made.bottom - made.top));
   native_window_wait(ctx, data, &r, window, NATIVE_EVENT(RESUME), 0);
   want = native_w32_client(win);
   native_w32_wait_rect(ctx, data, &r, window, want);
   native_window_settle(ctx, data, &r, VIDEO_WINDOW_SETTLE_USEC + 100000);
   native_w32_no_save("placed at once", &saves);
   native_w32_toggle(ctx, data, &r, window, &home->rect, want);
   state = (win32_video_window_t*)window->state;
   CHECK(!state->common.request.settings.dims);

   native_w32_remake(ctx, data, request, window);
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);
}

/* Focus given to the window and back to the main window */
static void native_w32_focus(const gfx_ctx_driver_t *ctx, void *data,
      const video_window_request_t *request,
      const video_window_native_t *window, bool on)
{
   unsigned seen;
   SetFocus(on ? native_w32_window(window) : main_window.hwnd);
   seen = native_window_wait(ctx, data, request, window,
         on ? NATIVE_EVENT(FOCUS_GAIN) : NATIVE_EVENT(FOCUS_LOSS), 0);
   CHECK(window->focused == on);
   CHECK(!(seen & NATIVE_EVENT(CLOSE)));
}

/* Brings the window to the foreground; whether it got there */
static bool native_w32_foreground(const gfx_ctx_driver_t *ctx, void *data,
      const video_window_request_t *request, HWND hwnd)
{
   SetForegroundWindow(hwnd);
   native_window_settle(ctx, data, request, 20000);
   return GetForegroundWindow() == hwnd;
}

/* Whether the mouse is held anywhere short of the whole desktop */
static bool native_w32_clipped(void)
{
   RECT clip;
   RECT all;
   all.left   = GetSystemMetrics(SM_XVIRTUALSCREEN);
   all.top    = GetSystemMetrics(SM_YVIRTUALSCREEN);
   all.right  = all.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
   all.bottom = all.top  + GetSystemMetrics(SM_CYVIRTUALSCREEN);
   return GetClipCursor(&clip) && !EqualRect(&clip, &all);
}

/* A grabbed mouse stays clipped while the focus moves between the main
 * window and the screen's window, and is let go when it goes to
 * another window, of the same thread too */
static void native_w32_clip(const gfx_ctx_driver_t *ctx, void *data,
      const video_window_request_t *request, HWND secondary)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   uint16_t flags                 = input_st->flags;
   HWND foreign = CreateWindowExA(0, "STATIC", "foreign",
         WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 160, 120, NULL, NULL,
         GetModuleHandle(NULL), NULL);
   CHECK(foreign != NULL);
   CHECK(native_w32_foreground(ctx, data, request, main_window.hwnd));
   input_st->flags |= INP_FLAG_GRAB_MOUSE_STATE;
   win32_clip_window(true);
   CHECK(native_w32_clipped());
   CHECK(native_w32_foreground(ctx, data, request, secondary));
   CHECK(native_w32_clipped());
   CHECK(native_w32_foreground(ctx, data, request, main_window.hwnd));
   CHECK(native_w32_clipped());
   CHECK(native_w32_foreground(ctx, data, request, secondary));
   /* The main window's focus gain clips again, so this side alone */
   SendMessage(secondary, WM_KILLFOCUS, (WPARAM)main_window.hwnd, 0);
   CHECK(native_w32_clipped());
   CHECK(native_w32_foreground(ctx, data, request, foreign));
   CHECK(!native_w32_clipped());
   CHECK(native_w32_foreground(ctx, data, request, main_window.hwnd));
   CHECK(native_w32_clipped());
   CHECK(native_w32_foreground(ctx, data, request, foreign));
   CHECK(!native_w32_clipped());
   ClipCursor(NULL);
   input_st->flags = flags;
   DestroyWindow(foreign);
   CHECK(native_w32_foreground(ctx, data, request, main_window.hwnd));
}

/* A down (1) and an up (2) of A, as the core's keyboard callback has them */
static unsigned native_w32_key_seen;

static void native_w32_key_event(bool down, unsigned code,
      uint32_t character, uint16_t mod)
{
   (void)character;
   (void)mod;
   if (code == RETROK_a)
      native_w32_key_seen |= down ? 1 : 2;
}

/* A screen's own window hands its keys on as the main window does, and
 * has no input context while no line of text is open */
static void native_w32_keys(HWND secondary)
{
   HIMC imc;
   runloop_state_t *runloop_st  = runloop_state_get_ptr();
   retro_keyboard_event_t saved = runloop_st->key_event;
   LPARAM scan                  = (LPARAM)0x1E << 16; /* A */

   imc = ImmGetContext(secondary);
   CHECK(!imc);
   if (imc)
      ImmReleaseContext(secondary, imc);
#ifdef HAVE_DINPUT
   input_keymaps_init_keyboard_lut(rarch_key_map_dinput);
   runloop_st->key_event = native_w32_key_event;
   native_w32_key_seen   = 0;
   SendMessage(secondary, WM_KEYDOWN, 'A', scan | 1);
   SendMessage(secondary, WM_KEYUP, 'A', scan | 1 | ((LPARAM)3 << 30));
   CHECK(native_w32_key_seen == 3);
   runloop_st->key_event = saved;
#else
   (void)saved;
   (void)scan;
   puts("UNAVAILABLE: no DirectInput key map; keys of a screen window not checked");
#endif
}

#ifdef HAVE_DINPUT
static void native_w32_send_key(WORD scan, bool down)
{
   INPUT in;
   memset(&in, 0, sizeof(in));
   in.type       = INPUT_KEYBOARD;
   in.ki.wScan   = scan;
   in.ki.dwFlags = KEYEVENTF_SCANCODE | (down ? 0 : KEYEVENTF_KEYUP);
   SendInput(1, &in, sizeof(in));
}

/* Polls DirectInput until A reads 'want', for up to a second; what it
 * read last */
static bool native_w32_dinput_a(const gfx_ctx_driver_t *ctx, void *data,
      const video_window_request_t *request, void *di, bool want)
{
   bool down;
   retro_time_t deadline = cpu_features_get_time_usec() + 1000000;
   do
   {
      native_window_drain(ctx, data, request);
      input_dinput.poll(di);
      down = input_dinput.input_state(di, NULL, NULL, NULL, 0,
            RETRO_DEVICE_KEYBOARD, 0, RETROK_a) != 0;
      if (down == want)
         break;
      retro_sleep(10);
   } while (cpu_features_get_time_usec() < deadline);
   return down;
}

/* With 'hwnd' in front, whether A pressed there read down */
static bool native_w32_dinput_at(const gfx_ctx_driver_t *ctx, void *data,
      const video_window_request_t *request, void *di, HWND hwnd)
{
   bool down;
   /* else SendInput would type into whatever is in front */
   if (!native_w32_foreground(ctx, data, request, hwnd))
   {
      CHECK(!"the window in front");
      return false;
   }
   /* a frame's poll first: it acquires a foreground device again */
   native_window_drain(ctx, data, request);
   input_dinput.poll(di);
   native_w32_send_key(0x1E, true);
   down = native_w32_dinput_a(ctx, data, request, di, true);
   native_w32_send_key(0x1E, false);
   CHECK(!native_w32_dinput_a(ctx, data, request, di, false));
   return down;
}

/* Polls at the focus messages of a switch from the main window to
 * native_w32_switch_to, as a poll on another thread can land there */
static void *native_w32_switch_di;
static HWND native_w32_switch_to;
static unsigned native_w32_switch_polls;
static unsigned native_w32_switch_up;

static LRESULT CALLBACK native_w32_switch_hook(int code, WPARAM wparam,
      LPARAM lparam)
{
   const CWPSTRUCT *msg = (const CWPSTRUCT*)lparam;
   if (     code == HC_ACTION
         && (   (msg->message == WM_KILLFOCUS
                  && msg->hwnd == main_window.hwnd)
             || (msg->message == WM_SETFOCUS
                  && msg->hwnd == native_w32_switch_to)))
   {
      input_dinput.poll(native_w32_switch_di);
      native_w32_switch_polls++;
      if (!input_dinput.input_state(native_w32_switch_di, NULL, NULL, NULL,
               0, RETRO_DEVICE_KEYBOARD, 0, RETROK_a))
         native_w32_switch_up++;
   }
   return CallNextHookEx(NULL, code, wparam, lparam);
}

/* A held from the main window into a screen's own window reads held
 * all through the switch */
static void native_w32_dinput_switch(const gfx_ctx_driver_t *ctx,
      void *data, const video_window_request_t *request, void *di,
      HWND secondary)
{
   HHOOK hook;
   if (!native_w32_foreground(ctx, data, request, main_window.hwnd))
   {
      CHECK(!"the main window in front");
      return;
   }
   native_w32_send_key(0x1E, true);
   CHECK(native_w32_dinput_a(ctx, data, request, di, true));
   native_w32_switch_di    = di;
   native_w32_switch_to    = secondary;
   native_w32_switch_polls = 0;
   native_w32_switch_up    = 0;
   hook = SetWindowsHookEx(WH_CALLWNDPROC, native_w32_switch_hook, NULL,
         GetCurrentThreadId());
   CHECK(hook != NULL);
   CHECK(native_w32_foreground(ctx, data, request, secondary));
   if (hook)
      UnhookWindowsHookEx(hook);
   native_w32_send_key(0x1E, false);
   CHECK(native_w32_switch_polls >= 2);
   CHECK(native_w32_switch_up == 0);
   CHECK(!native_w32_dinput_a(ctx, data, request, di, false));
}

/* DirectInput's keyboard: with Separate Screen Windows on, read with
 * the main window or a screen's own window in front, not with another,
 * of this process too; with the Windows keys disabled too, the main
 * window keeping its foreground level. With it off, the main window's
 * foreground level alone. A switch of the setting holds without a
 * restart. */
static void native_w32_dinput(const gfx_ctx_driver_t *ctx, void *data,
      const video_window_request_t *request, HWND secondary)
{
   void *di;
   settings_t *settings = config_get_ptr();
   bool nowinkey        = settings->bools.input_nowinkey_enable;
   bool windows         = settings->bools.video_windows_enable;
   HWND foreign         = CreateWindowExA(0, "STATIC", "foreign",
         WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 160, 120, NULL, NULL,
         GetModuleHandle(NULL), NULL);

   CHECK(foreign != NULL);
   CHECK(native_w32_foreground(ctx, data, request, secondary));
   settings->bools.input_nowinkey_enable = true;
   settings->bools.video_windows_enable  = true;
   if ((di = input_dinput.init(NULL)))
   {
      CHECK(native_w32_dinput_at(ctx, data, request, di, secondary));
      CHECK(!native_w32_dinput_at(ctx, data, request, di, foreign));
      CHECK(native_w32_dinput_at(ctx, data, request, di, main_window.hwnd));
      input_dinput.free(di);
   }
   else
      CHECK(!"DirectInput with the Windows keys disabled");
   settings->bools.input_nowinkey_enable = false;
   settings->bools.video_windows_enable  = false;
   if ((di = input_dinput.init(NULL)))
   {
      CHECK(!native_w32_dinput_at(ctx, data, request, di, secondary));
      CHECK(native_w32_dinput_at(ctx, data, request, di, main_window.hwnd));
      settings->bools.video_windows_enable = true;
      CHECK(native_w32_dinput_at(ctx, data, request, di, secondary));
      CHECK(!native_w32_dinput_at(ctx, data, request, di, foreign));
      CHECK(native_w32_dinput_at(ctx, data, request, di, main_window.hwnd));
      native_w32_dinput_switch(ctx, data, request, di, secondary);
      settings->bools.video_windows_enable = false;
      CHECK(!native_w32_dinput_at(ctx, data, request, di, secondary));
      CHECK(native_w32_dinput_at(ctx, data, request, di, main_window.hwnd));
      input_dinput.free(di);
   }
   else
      CHECK(!"DirectInput");
   settings->bools.input_nowinkey_enable = nowinkey;
   settings->bools.video_windows_enable  = windows;
   if (foreign)
      DestroyWindow(foreign);
}
#endif

#ifdef HAVE_DINPUT
#ifndef WM_POINTERDOWN
#define WM_POINTERDOWN           0x0246
#endif
#ifndef WM_POINTERUP
#define WM_POINTERUP             0x0247
#endif
#ifndef WM_POINTERCAPTURECHANGED
#define WM_POINTERCAPTURECHANGED 0x024C
#endif

/* A place no touch here has, left in the lent span by a poll that
 * lists none */
#define NATIVE_W32_NO_TOUCH VIDEO_POS_PACK(0x7fff, 0x7fff)

/* Whether DirectInput's poll lists a touch */
static bool native_w32_touched(void *di)
{
   uint32_t *touches = input_driver_touches_lend();
   touches[0]        = NATIVE_W32_NO_TOUCH;
   input_dinput.poll(di);
   return touches[0] != NATIVE_W32_NO_TOUCH;
}

/* Touch 1 down in a screen's own window, at its client area's 10,10 */
static void native_w32_touch_down(HWND secondary, LPARAM *at)
{
   POINT point;
   point.x = 10;
   point.y = 10;
   ClientToScreen(secondary, &point);
   *at     = MAKELPARAM(point.x, point.y);
   SendMessage(secondary, WM_POINTERDOWN, 1, *at);
}

/* Taken from the window as DestroyWindow takes it down */
static HWND native_w32_lost_in;

static LRESULT CALLBACK native_w32_lost_hook(int code, WPARAM wparam,
      LPARAM lparam)
{
   const CWPSTRUCT *msg = (const CWPSTRUCT*)lparam;
   if (     code == HC_ACTION
         && msg->message == WM_DESTROY
         && msg->hwnd == native_w32_lost_in)
      SendMessage(msg->hwnd, WM_POINTERCAPTURECHANGED, 1, 0);
   return CallNextHookEx(NULL, code, wparam, lparam);
}

/* A touch's end reaches the driver from a screen's own window its user
 * has closed, which stays until its owner takes it down, and from one
 * being taken down, already out of the list of windows */
static void native_w32_touch_ends(const gfx_ctx_driver_t *ctx, void *data,
      video_window_request_t *request, video_window_native_t *window)
{
   HHOOK hook;
   LPARAM at;
   void *di = input_dinput.init(NULL);
   if (!di)
   {
      CHECK(!"DirectInput");
      return;
   }
   native_w32_touch_down(native_w32_window(window), &at);
   CHECK(native_w32_touched(di));
   PostMessage(native_w32_window(window), WM_CLOSE, 0, 0);
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(CLOSE), 0);
   SendMessage(native_w32_window(window), WM_POINTERUP, 1, at);
   CHECK(!native_w32_touched(di));
   ctx->windows->destroy(data, window);
   request->generation = video_driver_window_generation();
   CHECK(ctx->windows->create(data, request, window));
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);

   native_w32_touch_down(native_w32_window(window), &at);
   CHECK(native_w32_touched(di));
   native_w32_lost_in = native_w32_window(window);
   hook = SetWindowsHookEx(WH_CALLWNDPROC, native_w32_lost_hook, NULL,
         GetCurrentThreadId());
   CHECK(hook != NULL);
   ctx->windows->destroy(data, window);
   if (hook)
      UnhookWindowsHookEx(hook);
   CHECK(!native_w32_touched(di));
   request->generation = video_driver_window_generation();
   CHECK(ctx->windows->create(data, request, window));
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);
   input_dinput.free(di);
}
#endif

static void native_w32_lifecycle(const gfx_ctx_driver_t *ctx, void *data,
      video_window_request_t *request, video_window_native_t *window)
{
   native_w32_monitor_t monitors[8];
   native_w32_main_t main_state;
   const native_w32_monitor_t *home;
   video_window_request_t other;
   video_window_native_t invalid;
   RECT rect, before;
   unsigned i, seen, last;
   HWND secondary = native_w32_window(window);
   unsigned count = native_w32_monitors(monitors, 8);
   native_w32_main_last = main_window.hwnd;

   fprintf(stderr, "native win32: %u monitor(s)\n", count);
   CHECK(count > 0);
   if (!count)
      return;
   home = native_w32_monitor_of(monitors, count,
         MonitorFromWindow(main_window.hwnd, MONITOR_DEFAULTTONEAREST));
   native_w32_main_get(&main_state);
   CHECK(strcmp(ctx->ident, "vk_w") == 0
         ? *(const HINSTANCE*)window->display == GetModuleHandle(NULL)
         : window->display == (void*)GetModuleHandle(NULL));
   CHECK(secondary && IsWindow(secondary) && secondary != main_window.hwnd);
   CHECK(GetWindowThreadProcessId(secondary, NULL) == GetCurrentThreadId());
   CHECK(GetClassName(secondary, native_w32_class, sizeof(native_w32_class)));
   CHECK(strcmp(native_w32_class, "RetroArch") != 0);
   CHECK(GetWindowLongPtr(secondary, GWLP_WNDPROC)
         != (LONG_PTR)win32_window_proc);
   CHECK(native_w32_titled(request) == 1);
   native_w32_titles(main_window.hwnd, secondary, request);
   /* Shown without taking the focus from the main window */
   CHECK(GetFocus() != secondary);
   /* After a restart, what was queued for the last lifetime's window
    * (a close and a resize) has to reach nothing */
   seen  = native_window_wait(ctx, data, request, window,
         NATIVE_EVENT(RESUME), 0);
   seen |= native_window_settle(ctx, data, request, 100000);
   CHECK(!(seen & NATIVE_EVENT(CLOSE)));
   /* The main window taken back: its list is still the one up */
   if (native_w32_kept && win32_window_was_taken())
   {
      video_window_display_t got[VIDEO_WINDOW_DISPLAYS_MAX];
      unsigned retry;
      window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX);
      retry = video_state_get_ptr()->windows_retry;
      fprintf(stderr, "native win32: main window taken back,"
            " %u retries since it was kept\n",
            retry - native_w32_kept_retry);
      CHECK(retry == native_w32_kept_retry);
   }
   native_w32_kept = false;
   CHECK(window->dims == request->settings.dims);
   CHECK(window->configured && window->presentable);
   CHECK(native_w32_main_intact(&main_state));
   native_w32_saves(ctx, data, request, window, &home->work);
   native_w32_updates(ctx, data, request, window, home,
         (unsigned)(home - monitors) + 1);
   secondary = native_w32_window(window);
   CHECK(native_w32_main_intact(&main_state));

   /* Resized by the user; the events follow where the window is */
   rect.left   = 0;
   rect.top    = 0;
   rect.right  = 400;
   rect.bottom = 300;
   AdjustWindowRectEx(&rect, NATIVE_W32_STYLE, FALSE, 0);
   SetWindowPos(secondary, NULL, 0, 0, rect.right - rect.left,
         rect.bottom - rect.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(GEOMETRY),
         VIDEO_SCALE_PACK(400, 300));
   SetRectEmpty(&rect);
   native_w32_wait_rect(ctx, data, request, window, rect);

   /* A preferred monitor, with saved bounds that are not on it: moved
    * onto it where they reach it, centred where they do not */
   request->settings.monitor = count;
   request->settings.pos     = VIDEO_POS_PACK(-200, -200);
   request->settings.pos_set = true;
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window, native_w32_expect(
         &monitors[count - 1].work, -200, -200, 320, 240, false));

   /* No preferred monitor: the one the bounds are mostly on, here
    * partly off its left edge */
   request->settings.monitor = 0;
   request->settings.pos     = VIDEO_POS_PACK(home->work.left - 100,
         home->work.top + 60);
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window, native_w32_expect(
         &home->work, home->work.left - 100, home->work.top + 60,
         320, 240, false));

   /* ... and saved bounds on none: the main window's */
   request->settings.pos     = VIDEO_POS_PACK(-30000, -30000);
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window, native_w32_expect(
         &home->work, 0, 0, 320, 240, true));

   /* A saved monitor that is gone: the main window's instead */
   request->settings.monitor = count;
   request->settings.pos     = VIDEO_POS_PACK(monitors[count - 1].work.left
         + 10, monitors[count - 1].work.top + 40);
   ctx->windows->update(data, window, request);
   native_window_settle(ctx, data, request, 50000);
   request->settings.monitor = count + 3;
   request->settings.pos     = VIDEO_POS_PACK(-30000, -30000);
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window, native_w32_expect(
         &home->work, 0, 0, 320, 240, true));
   CHECK(native_w32_main_intact(&main_state));

   /* Moved by the user onto the last monitor */
   rect = native_w32_expect(&monitors[count - 1].work,
         monitors[count - 1].work.left + 40, monitors[count - 1].work.top
         + 40, 320, 240, false);
   before = rect;
   AdjustWindowRectEx(&rect, NATIVE_W32_STYLE, FALSE, 0);
   SetWindowPos(secondary, NULL, rect.left, rect.top, 0, 0,
         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
   native_w32_wait_rect(ctx, data, request, window, before);

   /* Borderless fullscreen where it is, then on a preferred monitor */
   request->settings.monitor    = 0;
   request->settings.fullscreen = true;
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window,
         monitors[count - 1].rect);
   CHECK(native_w32_fullscreen_style(secondary));
   request->settings.monitor    = 1;
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window, monitors[0].rect);
   CHECK(native_w32_fullscreen_style(secondary));

   /* A window again with automatic bounds: where it stood before */
   request->settings.fullscreen = false;
   request->settings.monitor    = 0;
   request->settings.dims       = 0;
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window, before);
   CHECK(!native_w32_fullscreen_style(secondary));

   /* Fullscreen again, then a window at a saved origin */
   request->settings.dims       = VIDEO_SCALE_PACK(320, 240);
   request->settings.fullscreen = true;
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window,
         monitors[count - 1].rect);
   request->settings.fullscreen = false;
   request->settings.pos        = VIDEO_POS_PACK(monitors[0].work.left + 50,
         monitors[0].work.top + 50);
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window, native_w32_expect(
         &monitors[0].work, monitors[0].work.left + 50,
         monitors[0].work.top + 50, 320, 240, false));
   CHECK(!native_w32_fullscreen_style(secondary));
   CHECK(native_w32_main_intact(&main_state));

   /* A request of an older generation changes nothing */
   native_window_settle(ctx, data, request, 100000);
   other                = *request;
   other.generation     = request->generation - 1;
   other.settings.pos   = VIDEO_POS_PACK(monitors[0].work.left + 200,
         monitors[0].work.top + 200);
   other.settings.dims  = VIDEO_SCALE_PACK(200, 150);
   ctx->windows->update(data, window, &other);
   seen = native_window_settle(ctx, data, request, 200000);
   CHECK(!(seen & NATIVE_EVENT(GEOMETRY)));
   CHECK(window->dims == VIDEO_SCALE_PACK(320, 240));

   /* Minimised and restored: skipped meanwhile, never closed. A move
    * asked for meanwhile is made once it is back. */
   ShowWindow(secondary, SW_MINIMIZE);
   seen = native_window_wait(ctx, data, request, window,
         NATIVE_EVENT(SUSPEND), 0);
   CHECK(!window->presentable);
   CHECK(window->dims == VIDEO_SCALE_PACK(320, 240));
   request->settings.pos = VIDEO_POS_PACK(monitors[0].work.left + 70,
         monitors[0].work.top + 70);
   ctx->windows->update(data, window, request);
   seen |= native_window_settle(ctx, data, request, 50000);
   CHECK(IsIconic(secondary) && !window->presentable);
   ShowWindow(secondary, SW_RESTORE);
   seen |= native_window_wait(ctx, data, request, window,
         NATIVE_EVENT(RESUME), 0);
   CHECK(window->presentable);
   CHECK(!(seen & NATIVE_EVENT(CLOSE)));
   native_w32_wait_rect(ctx, data, request, window, native_w32_expect(
         &monitors[0].work, monitors[0].work.left + 70,
         monitors[0].work.top + 70, 320, 240, false));
   CHECK(native_w32_main_intact(&main_state));

   /* Maximised by the user, then placed: from its restored state. No
    * pump in between, where Wine without a window manager may restore
    * it itself. */
   ShowWindow(secondary, SW_MAXIMIZE);
   CHECK(IsZoomed(secondary));
   request->settings.pos = VIDEO_POS_PACK(monitors[0].work.left + 60,
         monitors[0].work.top + 60);
   ctx->windows->update(data, window, request);
   CHECK(!IsZoomed(secondary));
   native_w32_wait_rect(ctx, data, request, window, native_w32_expect(
         &monitors[0].work, monitors[0].work.left + 60,
         monitors[0].work.top + 60, 320, 240, false));
   CHECK(window->presentable);

   native_gl_binding(ctx, data, window);
   CHECK(native_w32_main_intact(&main_state));

   /* Focus in and out, from the main window (a restore may have given
    * the window the focus) */
   SetFocus(main_window.hwnd);
   native_window_settle(ctx, data, request, 20000);
   CHECK(!window->focused);
   native_w32_focus(ctx, data, request, window, true);
   /* Either window in front is RetroArch's focus; another one is not */
   CHECK(native_w32_foreground(ctx, data, request, secondary));
   CHECK(native_window_has_focus(ctx, data, request, true));
   native_w32_focus(ctx, data, request, window, false);
   CHECK(native_w32_foreground(ctx, data, request, main_window.hwnd));
   CHECK(native_window_has_focus(ctx, data, request, true));
   {
      HWND foreign = CreateWindowExA(0, "STATIC", "foreign",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 160, 120, NULL, NULL,
            GetModuleHandle(NULL), NULL);
      CHECK(foreign != NULL);
      CHECK(native_w32_foreground(ctx, data, request, foreign));
      CHECK(native_window_has_focus(ctx, data, request, false));
      DestroyWindow(foreign);
   }
   CHECK(native_w32_foreground(ctx, data, request, main_window.hwnd));
   native_w32_clip(ctx, data, request, secondary);
   native_w32_keys(secondary);
#ifdef HAVE_DINPUT
   native_w32_dinput(ctx, data, request, secondary);
#endif
   SetFocus(main_window.hwnd);
   native_window_settle(ctx, data, request, 20000);
   CHECK(!window->focused);

   /* Close and focus loss outlast a flood the consumer has no room for */
   for (i = 0; i < 128; i++)
      PostMessage(secondary, WM_KILLFOCUS, 0, 0);
   PostMessage(secondary, WM_CLOSE, 0, 0);
   native_w32_pump(data);
   {
      unsigned dims = VIDEO_SCALE_PACK(640, 480);
      bool quit     = false;
      bool resize   = false;
      ctx->check_window(data, &quit, &resize, &dims);
      CHECK(!quit);
   }
   CHECK(ctx->windows->poll(data, NULL, 0) == 0);
   for (i = 0, seen = 0; i < 16; i++)
   {
      video_window_event_t one;
      if (!ctx->windows->poll(data, &one, 1))
         break;
      CHECK(one.screen == request->screen);
      CHECK(one.generation == request->generation);
      CHECK(one.user == (one.kind == VIDEO_WINDOW_EVENT_CLOSE));
      seen |= 1u << one.kind;
   }
   CHECK(i <= 6);
   CHECK(seen & NATIVE_EVENT(CLOSE));
   CHECK(seen & NATIVE_EVENT(FOCUS_LOSS));
   CHECK(!window->presentable && !window->focused);
   /* Still there, for its owner to destroy */
   CHECK(IsWindow(secondary));
   CHECK(native_w32_main_intact(&main_state));
   CHECK(ctx->windows->bind_gl == NULL
         || !ctx->windows->bind_gl(data, window));

   /* What is still queued for the closed window cannot reach the one
    * that replaces it */
   PostMessage(secondary, WM_SIZE, SIZE_RESTORED, MAKELPARAM(500, 400));
   PostMessage(secondary, WM_CLOSE, 0, 0);
   last = request->generation;
   ctx->windows->destroy(data, window);
   CHECK(window->state == NULL && window->surface == NULL);
   CHECK(!IsWindow(secondary));
   request->generation = video_driver_window_generation();
   CHECK(request->generation > last);
   CHECK(ctx->windows->create(data, request, window));
   CHECK(window->generation == request->generation);
   seen = native_window_wait(ctx, data, request, window,
         NATIVE_EVENT(RESUME), 0);
   seen |= native_window_settle(ctx, data, request, 50000);
   CHECK(!(seen & NATIVE_EVENT(CLOSE)));
   CHECK(window->presentable);
   CHECK(window->dims == request->settings.dims);
   secondary = native_w32_window(window);

   /* Closing the focused window takes its focus with it */
   native_w32_focus(ctx, data, request, window, true);
   PostMessage(secondary, WM_CLOSE, 0, 0);
   seen = native_window_drain(ctx, data, request);
   CHECK(seen & NATIVE_EVENT(CLOSE));
   CHECK(native_window_closed_user);
   CHECK(seen & NATIVE_EVENT(FOCUS_LOSS));
   CHECK(!window->focused && !window->presentable);
   /* ... and the closed window reports nothing more */
   SetWindowPos(secondary, NULL, 0, 0, 200, 200,
         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
   SetFocus(secondary);
   SetFocus(main_window.hwnd);
   CHECK(!native_window_settle(ctx, data, request, 50000));
   ctx->windows->destroy(data, window);
   request->generation = video_driver_window_generation();
   CHECK(ctx->windows->create(data, request, window));
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);
   secondary = native_w32_window(window);

   /* The system menu's close, which Alt+F4 sends too */
   PostMessage(secondary, WM_SYSCOMMAND, SC_CLOSE, 0);
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(CLOSE), 0);
   CHECK(native_window_closed_user);
   CHECK(IsWindow(secondary));
   CHECK(native_w32_main_intact(&main_state));
   ctx->windows->destroy(data, window);
   request->generation = video_driver_window_generation();
   CHECK(ctx->windows->create(data, request, window));
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);
   secondary = native_w32_window(window);

   /* Destroyed by something else: closed, and nothing is done to the
    * window again */
   DestroyWindow(secondary);
   request->settings.pos = VIDEO_POS_PACK(monitors[0].work.left + 80,
         monitors[0].work.top + 80);
   ctx->windows->update(data, window, request);
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(CLOSE), 0);
   CHECK(!native_window_closed_user);
   CHECK(!window->presentable);
   CHECK(ctx->windows->bind_gl == NULL
         || !ctx->windows->bind_gl(data, window));
   ctx->windows->destroy(data, window);
   CHECK(window->state == NULL);
   native_window_settle(ctx, data, request, 50000);
   CHECK(native_w32_main_intact(&main_state));

   /* Game Screen 1's window on a spare id: titled for its screen */
   {
      video_window_request_t spare, id;
      video_window_native_t one;
      native_window_spare(request, &spare);
      id         = spare;
      id.screens = 0;
      memset(&one, 0, sizeof(one));
      CHECK(ctx->windows->create(data, &spare, &one));
      CHECK(native_w32_titled(&spare) == 1);
      CHECK(native_w32_titled(&id) == 0);
      if (one.state)
         native_w32_titles(main_window.hwnd, native_w32_window(&one),
               &spare);
      ctx->windows->destroy(data, &one);
      CHECK(!native_window_settle(ctx, data, &spare, 50000));
   }

   /* Refused requests leave nothing behind and nothing retries them */
   request->generation = video_driver_window_generation();
   memset(&invalid, 0, sizeof(invalid));
   other = *request;
   other.generation = 0;
   CHECK(!ctx->windows->create(data, &other, &invalid));
   other = *request;
   other.screen = 0;
   CHECK(!ctx->windows->create(data, &other, &invalid));
   other = *request;
   other.screen = RETRO_VIDEO_VIEWS_MAX;
   CHECK(!ctx->windows->create(data, &other, &invalid));
   other = *request;
   other.settings.mode = VIDEO_WINDOW_ATTACHED;
   CHECK(!ctx->windows->create(data, &other, &invalid));
   other = *request;
   other.settings.dims = VIDEO_SCALE_PACK(0, 240);
   CHECK(!ctx->windows->create(data, &other, &invalid));
#ifdef HAVE_THREADS
   {
      /* Only the main window's thread pumps a window's messages */
      native_w32_elsewhere_t task;
      sthread_t *thread;
      memset(&task, 0, sizeof(task));
      task.ctx     = ctx;
      task.data    = data;
      task.request = *request;
      thread       = sthread_create(native_w32_create_elsewhere, &task);
      CHECK(thread != NULL);
      if (thread)
         sthread_join(thread);
      CHECK(!task.created && !task.window.state);
   }
#endif
   CHECK(!invalid.state && !invalid.surface && !invalid.display);
   CHECK(!native_window_settle(ctx, data, request, 200000));
   CHECK(native_w32_titled(request) == 0);
   CHECK(ctx->windows->create(data, request, window));
   CHECK(!ctx->windows->create(data, request, &invalid));
   CHECK(!invalid.state && !invalid.surface);
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);
   CHECK(native_w32_titled(request) == 1);

   /* Made fullscreen on a chosen monitor; then a window with automatic
    * bounds: the main window's size, centred on its monitor */
   ctx->windows->destroy(data, window);
   request->generation          = video_driver_window_generation();
   request->settings.fullscreen = true;
   request->settings.monitor    = 1;
   CHECK(ctx->windows->create(data, request, window));
   native_window_wait(ctx, data, request, window, NATIVE_EVENT(RESUME), 0);
   secondary = native_w32_window(window);
   rect      = native_w32_client(secondary);
   CHECK(EqualRect(&rect, &monitors[0].rect));
   CHECK(native_w32_fullscreen_style(secondary));
   CHECK(window->dims == VIDEO_SCALE_PACK(rect.right - rect.left,
         rect.bottom - rect.top));
   GetClientRect(main_window.hwnd, &rect);
   request->settings.fullscreen = false;
   request->settings.monitor    = 0;
   request->settings.dims       = 0;
   ctx->windows->update(data, window, request);
   native_w32_wait_rect(ctx, data, request, window, native_w32_expect(
         &home->work, 0, 0, rect.right, rect.bottom, true));
   CHECK(!native_w32_fullscreen_style(secondary));
   request->settings.dims       = VIDEO_SCALE_PACK(320, 240);

   native_w32_sizemove(ctx, data, request, window);
   native_w32_sizemove_pumped(ctx, data, request, window);
   CHECK(native_w32_main_intact(&main_state));
#ifdef NATIVE_WGL
   if (strcmp(ctx->ident, "wgl") == 0)
   {
      native_wgl_failures(ctx, data, request, window);
      CHECK(native_w32_main_intact(&main_state));
   }
#endif
#ifdef HAVE_DINPUT
   native_w32_touch_ends(ctx, data, request, window);
#endif
   native_w32_monitors_check(ctx, data, request);
}

/* The main window left up by the last lifetime goes without taking the
 * list another driver put up since; a cold start replaces it, and a
 * main window not kept takes its own down */
static void native_w32_teardown(const char *ident, enum gfx_ctx_api api,
      bool core)
{
   static video_window_display_t foreign[1];
   native_w32_monitor_t monitors[VIDEO_WINDOW_DISPLAYS_MAX];
   video_window_display_t got[VIDEO_WINDOW_DISPLAYS_MAX];
   const gfx_ctx_driver_t *ctx;
   unsigned n, want;
   void *data = NULL;
   native_w32_kept = false;
   memset(foreign, 0, sizeof(foreign));
   foreign[0].ordinal = 1;
   foreign[0].valid   = foreign[0].on = foreign[0].physical = true;
   foreign[0].monitor = true;
   strlcpy(foreign[0].name, "foreign", sizeof(foreign[0].name));
   video_driver_publish_window_displays(foreign, 1);
   win32_window_release_kept();
   CHECK(window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX)
         == 1 && string_is_equal(got[0].name, "foreign"));
#ifdef HAVE_VULKAN
   if (strcmp(ident, "vk_w") == 0)
      ctx = video_context_driver_init(false, config_get_ptr(), NULL,
            &gfx_ctx_w_vk, ident, api, 1, 0, false, &data);
   else
#endif
   if (strcmp(ident, "d3d") == 0)
      ctx = native_w32_d3d_init(&data);
   else
      ctx = video_context_driver_init_first(NULL, ident, api,
            core ? 3 : 0, core ? 2 : 0, false, &data);
   CHECK(ctx != NULL);
   if (!ctx)
      return;
   if (!ctx->set_video_mode(data, VIDEO_SCALE_PACK(640, 480), false))
   {
      CHECK(!"set_video_mode");
      return;
   }
   /* Before anything pumped */
   want = native_w32_monitors(monitors, VIDEO_WINDOW_DISPLAYS_MAX);
   n    = window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX);
   fprintf(stderr, "native win32: %u monitor(s) published at init%s\n",
         n, n && string_is_equal(got[0].name, "foreign")
         ? ", the foreign list" : "");
   CHECK(native_w32_monitors_match(monitors, want, got, n));
   native_w32_monitors_wait(ctx, data, NULL, monitors, want, got);
   /* Quitting: not kept */
   runloop_state_get_ptr()->flags |= RUNLOOP_FLAG_SHUTDOWN_INITIATED;
   ctx->destroy(data);
   runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_SHUTDOWN_INITIATED;
   CHECK(window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX)
         == 0);
}
#endif
