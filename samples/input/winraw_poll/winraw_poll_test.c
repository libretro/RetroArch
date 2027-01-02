/* winraw: the keyboard and mouse read in bulk by the poll.
 *
 * The real driver, cross-built with mingw-w64 and run under Wine on a
 * virtual display. The window that has the focus is made and pumped
 * by a second thread, as the RetroArch window is by the video thread
 * under threaded video; the driver is started from that thread too,
 * as a video driver's init starts it; the test's main thread polls.
 *
 * Checked here:
 *
 * - init makes no window; the first poll does, on the polling thread;
 * - keys injected with SendInput() while nothing pumps are all there
 *   after one poll: in the key table, and as key events delivered on
 *   the polling thread, in order, with the modifier held at the time;
 *   they were read in bulk, none as a message, and none is left in the
 *   queue afterwards to be read twice;
 * - reports the pump gets to first: the callback takes the one its
 *   message carries and reads the rest in bulk, in order, and their
 *   key events still wait for the poll;
 * - with nothing waiting, a poll makes one read and a pump makes none;
 * - a read made for the controller driver, whose poll comes first, is
 *   not repeated by this driver's poll, which still delivers what it
 *   took;
 * - a wait on the queue for any input ends at once with a report
 *   waiting, and a wait that leaves raw input out does not, which is
 *   the wait the paused loop makes on this thread;
 * - the frontend's pump (ui_win32.c's, as it ships) asks for every
 *   message, with no range: a window pumped only with ranges was shown
 *   as not responding within seconds of a key held in another
 *   application. It takes the first report as a message and the
 *   callback reads the rest in bulk; their keys come out of the poll,
 *   which then has nothing to read;
 * - a controller's report in a bulk read is passed to the controller
 *   driver;
 * - which modifier keys are held is read from the key table, and only
 *   the lock keys' toggles from the published value;
 * - touches handed on by the main window and a screen's own window are
 *   published at the poll, earliest first, each in its window's client
 *   coordinates and with the window it went down in, down until lifted
 *   or until its window loses it, with a frame beside them when no raw
 *   mouse is listed; a second down for one held starts it again;
 * - free takes the window down, and twenty restarts each do the same;
 * - with everything on one thread, as without threaded video, the
 *   same holds.
 *
 * What it cannot check is the thing only Windows can answer: whether
 * Windows, like Wine, gives raw input to a window whose thread does
 * not have the focus. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <windows.h>

/* Every peek, and those that left messages out with a range: Windows
 * showed a window pumped only with ranges as not responding. */
static unsigned long test_peeks, test_ranged_peeks;
static BOOL WINAPI test_peek_message(LPMSG msg, HWND wnd, UINT first,
      UINT last, UINT remove)
{
   test_peeks++;
   if (first || last)
      test_ranged_peeks++;
   return PeekMessageA(msg, wnd, first, last, remove);
}
#define PeekMessageA test_peek_message

static const void *watched_queue;
static unsigned queue_copies;

static void *test_copy(void *dst, const void *src, size_t len)
{
   if (src == watched_queue)
      queue_copies++;
   return memcpy(dst, src, len);
}

static unsigned test_shift;
static int test_bulk;

static UINT WINAPI test_raw_buffer(PRAWINPUT buf, PUINT size, UINT header)
{
   unsigned i;
   if (!test_bulk)
      return GetRawInputBuffer(buf, size, header);
   if (test_bulk == 2)
   {
      static const int dx[] = { 32760, 20, -3, 0, -5, -1, 6 };
      if (*size < 7 * 64)
         return (UINT)-1;
      memset(buf, 0, 7 * 64);
      for (i = 0; i < 7; i++)
      {
         RAWINPUT *ri = (RAWINPUT*)((BYTE*)buf + i * 64);
         RAWMOUSE *m  = (RAWMOUSE*)((BYTE*)&ri->data + test_shift);
         ri->header.dwType  = RIM_TYPEMOUSE;
         ri->header.dwSize  = 64;
         ri->header.hDevice = (HANDLE)(uintptr_t)(i == 6 ? 2 : 1);
         m->lLastX = dx[i];
         m->lLastY = -dx[i];
         if (i == 3)
            m->usButtonFlags = RI_MOUSE_LEFT_BUTTON_DOWN;
      }
      return 7;
   }
   if (*size < 3 * 64)
      return (UINT)-1;
   memset(buf, 0, 3 * 64);
   for (i = 0; i < 3; i++)
   {
      RAWINPUT *ri = (RAWINPUT*)((BYTE*)buf + i * 64);
      RAWHID *hid  = (RAWHID*)((BYTE*)&ri->data + test_shift);
      ri->header.dwType  = RIM_TYPEHID;
      ri->header.dwSize  = 64;
      ri->header.hDevice = (HANDLE)(uintptr_t)(i == 2 ? 2 : 1);
      hid->dwSizeHid     = 7;
      hid->dwCount       = i == 1 ? 1 : 2;
   }
   return 3;
}

#define GetRawInputBuffer test_raw_buffer
#define memcpy test_copy
#include "input/drivers/winraw_input.c"
#undef memcpy
#undef GetRawInputBuffer
#include "gfx/common/win32_foreground.h"

/* The frontend, as far as the driver links against it. */
uint8_t g_win32_flags;
ui_window_win32_t main_window;
struct retro_keybind *input_config_binds[MAX_USERS];
struct retro_keybind *input_autoconf_binds[MAX_USERS];
enum retro_key rarch_keysym_lut[RETROK_LAST];
const struct rarch_key_map rarch_key_map_winraw[] = { { 0, RETROK_UNKNOWN } };
static settings_t stub_settings;
static struct menu_state stub_menu;
settings_t *config_get_ptr(void) { return &stub_settings; }
/* the settings a driver asks for by name, read from the ones above */
#include "../input_config_stubs.h"

/* A port's keyboard, as the frontend works it out from the port's pin
 * and number: the rule itself (input/common/input_device_pins.h), fed
 * from the stub settings each time it is asked. */
#include "input/common/input_device_pins.h"
static char     stub_pin_ident[MAX_INPUT_DEVICES][INPUT_PIN_LEN];
static unsigned stub_pin_listed;
void input_keyboard_pins_set_devices(const char (*base)[64], unsigned n)
{
   memset(stub_pin_ident, 0, sizeof(stub_pin_ident));
   if (n)
      input_pins_identities(stub_pin_ident, base, n);
   stub_pin_listed = n;
}
static unsigned winraw_test_choices;
int input_keyboard_port_choice(unsigned port)
{
   int8_t choice[MAX_USERS];
   winraw_test_choices++;
   input_pins_resolve(choice,
         (const char (*)[INPUT_PIN_LEN])stub_settings.arrays.input_keyboard_device,
         stub_settings.uints.input_keyboard_index, MAX_USERS,
         (const char (*)[INPUT_PIN_LEN])stub_pin_ident, stub_pin_listed);
   return choice[port];
}

/* and its mouse, the same way */
static char     stub_mouse_ident[MAX_INPUT_DEVICES][INPUT_PIN_LEN];
static unsigned stub_mouse_listed;
void input_mouse_pins_set_devices(const char (*base)[64], unsigned n)
{
   memset(stub_mouse_ident, 0, sizeof(stub_mouse_ident));
   if (n > MAX_INPUT_DEVICES)
      n = MAX_INPUT_DEVICES;
   if (n)
      input_pins_identities(stub_mouse_ident, base, n);
   stub_mouse_listed = n;
}
unsigned input_mouse_port_index(unsigned port)
{
   int16_t choice[MAX_USERS];
   input_pins_resolve_mice(choice,
         (const char (*)[INPUT_PIN_LEN])stub_settings.arrays.input_mouse_device,
         stub_settings.uints.input_mouse_index, MAX_USERS,
         (const char (*)[INPUT_PIN_LEN])stub_mouse_ident, stub_mouse_listed);
   return choice[port] < 0 ? MAX_INPUT_DEVICES : (unsigned)choice[port];
}
struct menu_state *menu_state_get_ptr(void) { return &stub_menu; }
bool menu_driver_alive(void) { return (stub_menu.flags & MENU_ST_FLAG_ALIVE) != 0; }
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_DBG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
void input_config_set_mouse_display_name(unsigned port, const char *name)
{ (void)port; (void)name; }
void input_config_set_keyboard_display_name(unsigned idx, const char *name)
{ (void)idx; (void)name; }
void input_config_clear_keyboard_display_names(void) { }
void input_config_clear_mouse_info(void) { }
void input_config_set_mouse_device(unsigned idx, const char *device,
      uint16_t vid, uint16_t pid, bool hidden)
{ (void)idx; (void)device; (void)vid; (void)pid; (void)hidden; }
void input_config_set_keyboard_ids(unsigned idx, uint16_t vid, uint16_t pid)
{ (void)idx; (void)vid; (void)pid; }
unsigned input_driver_lightgun_id_convert(unsigned id) { return id; }
bool input_driver_pointer_is_offscreen(int16_t x, int16_t y)
{ (void)x; (void)y; return false; }
void input_keymaps_init_keyboard_lut(const struct rarch_key_map *map)
{ (void)map; }
void joypad_driver_reinit(void *data, const char *name)
{ (void)data; (void)name; }
retro_task_t *task_init(void) { return NULL; }
bool task_queue_push(retro_task_t *task) { (void)task; return false; }
void task_set_flags(retro_task_t *task, uint8_t flags, bool set)
{ (void)task; (void)flags; (void)set; }
bool video_driver_get_viewport_info(struct video_viewport *vp)
{ (void)vp; return false; }
bool video_driver_translate_coord_viewport(struct video_viewport *vp,
      int mouse_x, int mouse_y, uint32_t *res_pos, uint32_t *res_screen_pos,
      bool report_oob)
{
   (void)vp; (void)mouse_x; (void)mouse_y; (void)res_pos;
   (void)res_screen_pos; (void)report_oob;
   return false;
}
/* The driver hands its mice and touches to the frontend at its poll. */
input_pointer_frame_t *input_driver_pointers_lend(void)
{
   static input_pointer_frame_t lent[MAX_USERS];
   return lent;
}

/* the frames of the last poll: the frontend reads the touches only
 * beside one */
static unsigned              pub_frame_n;
static unsigned              pub_frame_flags;
static input_pointer_frame_t pub_frame0;
void input_driver_publish_pointers(const input_pointer_frame_t *frames,
      unsigned count, unsigned flags)
{
   pub_frame_flags = flags;
   pub_frame_n     = count;
   if (count)
      pub_frame0 = frames[0];
}
void input_driver_publish_window_pointers(const input_pointer_frame_t *frames,
      const input_video_window_t *windows, unsigned count, unsigned flags)
{
   (void)windows;
   input_driver_publish_pointers(frames, count, flags);
}
uint32_t *input_driver_touches_lend(void)
{
   static uint32_t lent[32];
   return lent;
}
input_video_window_t *input_driver_pointer_windows_lend(void)
{
   static input_video_window_t lent[MAX_USERS];
   return lent;
}
input_video_window_t *input_driver_touch_windows_lend(void)
{
   static input_video_window_t lent[32];
   return lent;
}

/* the touches of the last poll */
static unsigned             pub_touch_n;
static uint32_t             pub_touch_pos[32];
static input_video_window_t pub_touch_win[32];
static unsigned             pub_touch_down;
void input_driver_publish_touches(const uint32_t *pos, unsigned count,
      unsigned present, unsigned down)
{
   (void)present;
   pub_touch_n    = count;
   pub_touch_down = down;
   memcpy(pub_touch_pos, pos, count * sizeof(*pos));
   memset(pub_touch_win, 0, sizeof(pub_touch_win));
}
void input_driver_publish_window_touches(const uint32_t *pos,
      const input_video_window_t *windows, unsigned count,
      unsigned present, unsigned down)
{
   (void)present;
   pub_touch_n    = count;
   pub_touch_down = down;
   memcpy(pub_touch_pos, pos, count * sizeof(*pos));
   memcpy(pub_touch_win, windows, count * sizeof(*windows));
}
unsigned input_driver_pointer_read_as(unsigned i) { (void)i; return 0; }
/* the main window, as the video driver has it */
static HWND stub_video_window;
uintptr_t video_driver_window_get(void) { return (uintptr_t)stub_video_window; }
/* as a video driver without a focus callback has it: the keys must not
 * go by it */
bool video_driver_has_focus(void) { return true; }
/* an open screen's own window in front */
static bool stub_screen_focus;
bool win32_video_window_open(HWND hwnd) { (void)hwnd; return stub_screen_focus; }
/* a screen's own window, window 1, by its client area on the desktop:
 * none until the touch checks set it */
static RECT     stub_screen_area;
static unsigned stub_screen_gen;
unsigned win32_video_window_under(POINT screen, unsigned *generation,
      POINT *client)
{
   *generation = 0;
   if (!PtInRect(&stub_screen_area, screen))
      return 0;
   *generation = stub_screen_gen;
   client->x   = screen.x - stub_screen_area.left;
   client->y   = screen.y - stub_screen_area.top;
   return 1;
}
bool win32_video_window_point(unsigned window, unsigned generation,
      POINT screen, POINT *client)
{
   if (window != 1 || generation != stub_screen_gen)
      return false;
   client->x = screen.x - stub_screen_area.left;
   client->y = screen.y - stub_screen_area.top;
   return true;
}
bool input_config_get_video_windows_enable(void) { return stub_screen_focus; }
void win32_clip_window(bool grab) { (void)grab; }
void win32_hotplug_arm(void) { }
bool win32_hotplug_due(void) { return false; }



/* a key event as the frontend receives it, and on which thread */
#define SEEN_MAX 64
static struct { bool down; unsigned code; uint16_t mod; DWORD tid; } seen[SEEN_MAX];
static unsigned seen_n;
static winraw_input_t *refill;

void input_keyboard_event(bool down, unsigned code, uint32_t character,
      uint16_t mod, unsigned device)
{
   (void)character; (void)device;
   if (refill)
   {
      /* A callback may immediately reuse the queue. */
      refill->kev[0] = WINRAW_KEV_PACK(0x20, true, 0);
      refill->kev[1] = WINRAW_KEV_PACK(0x21, true, 0);
      refill->kev_n  = 2;
      refill = NULL;
   }
   if (seen_n < SEEN_MAX)
   {
      seen[seen_n].down = down;
      seen[seen_n].code = code;
      seen[seen_n].mod  = mod;
      seen[seen_n].tid  = GetCurrentThreadId();
      seen_n++;
   }
}
/* the scancode itself, so the test can see which key came through */
enum retro_key input_keymaps_translate_keysym_to_rk(unsigned sym)
{ return (enum retro_key)sym; }

static uint16_t published_mods;
uint16_t win32_get_keyboard_mods(void) { return published_mods; }

/* the controller driver's entry for reports read in bulk */
static unsigned hid_taken;
static DWORD    hid_taken_size;
static unsigned hid_following;
void winraw_joypad_take_hid(HANDLE device, const BYTE *data,
      DWORD report_size, DWORD count, const RAWHID *following)
{
   (void)device; (void)data;
   if (test_bulk && following && hid_taken < 3)
      hid_following |= 1u << hid_taken;
   hid_taken++;
   hid_taken_size = report_size * count;
}

static unsigned failures;

#define CHECK(cond, ...) do { \
   if (!(cond)) { printf("   FAIL "); printf(__VA_ARGS__); printf("\n"); failures++; } \
} while (0)

static winraw_input_t *wr;

/* ---- the "video thread": owns the focused window, pumps it, and is
 * where the driver is started from ---------------------------------- */
static HANDLE vt_ready, vt_quit;
static HWND   vt_window;
/* a screen's own window, hidden */
static HWND   vt_screen;
static DWORD  vt_tid;
static void  *vt_init_result;
static retro_atomic_int_t vt_do_init;

static win32_foreground_t foreground;
HWND win32_foreground_window(void) { return win32_foreground_get(&foreground); }

static LRESULT CALLBACK plain_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
   win32_foreground_message(&foreground, m);
   /* touches, offered to the driver as win32_wnd_proc_route() does in
    * the main window and a screen's own window */
   if (     (m == WM_POINTERDOWN || m == WM_POINTERUP
         ||  m == WM_POINTERUPDATE || m == WM_POINTERCAPTURECHANGED)
         && winraw_handle_message(m, wp, lp))
      return 0;
   return DefWindowProcA(w, m, wp, lp);
}

static DWORD WINAPI video_thread(LPVOID arg)
{
   WNDCLASSA wc;
   MSG msg;
   (void)arg;

   vt_tid = GetCurrentThreadId();
   memset(&wc, 0, sizeof(wc));
   wc.lpfnWndProc   = plain_proc;
   wc.hInstance     = GetModuleHandleA(NULL);
   wc.lpszClassName = "winraw-poll-test";
   RegisterClassA(&wc);
   vt_screen = CreateWindowExA(0, wc.lpszClassName, "s",
         WS_POPUP, 300, 10, 160, 120, NULL, NULL, wc.hInstance, NULL);
   vt_window = CreateWindowExA(0, wc.lpszClassName, "t",
         WS_OVERLAPPEDWINDOW | WS_VISIBLE, 10, 10, 200, 100,
         NULL, NULL, wc.hInstance, NULL);
   if (vt_window)
   {
      SetForegroundWindow(vt_window);
      SetFocus(vt_window);
   }
   SetEvent(vt_ready);

   while (WaitForSingleObject(vt_quit, 2) == WAIT_TIMEOUT)
   {
      while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
         DispatchMessageA(&msg);
      if (retro_atomic_load_acquire_int(&vt_do_init) == 1)
      {
         vt_init_result = winraw_init("null");
         retro_atomic_store_release_int(&vt_do_init, 2);
      }
   }
   if (vt_window)
      DestroyWindow(vt_window);
   if (vt_screen)
      DestroyWindow(vt_screen);
   return 0;
}

static void *init_on_video_thread(void)
{
   unsigned spins;
   vt_init_result = NULL;
   retro_atomic_store_release_int(&vt_do_init, 1);
   for (spins = 0; spins < 2000
         && retro_atomic_load_acquire_int(&vt_do_init) != 2; spins++)
      Sleep(1);
   retro_atomic_store_release_int(&vt_do_init, 0);
   return vt_init_result;
}

static void key(WORD scan, bool down)
{
   INPUT in;
   memset(&in, 0, sizeof(in));
   in.type       = INPUT_KEYBOARD;
   in.ki.wScan   = scan;
   in.ki.dwFlags = KEYEVENTF_SCANCODE | (down ? 0 : KEYEVENTF_KEYUP);
   SendInput(1, &in, sizeof(in));
}

/* The frontend's pump, ui_application_win32_next_message() as it ships
 * (lifted from ui/drivers/ui_win32.c by the Makefile), dispatching as
 * the frontend does without the main window's accelerators. */
static void ui_application_win32_dispatch(MSG *msg)
{
   TranslateMessage(msg);
   DispatchMessageA(msg);
}
#include "ui_next_message.c"

static void frontend_pump(void)
{
   while (ui_application_win32_next_message()) { }
}

static unsigned wm_input_waiting(void)
{
   MSG msg;
   unsigned n = 0;
   while (PeekMessageA(&msg, NULL, WM_INPUT, WM_INPUT, PM_REMOVE))
      n++;
   return n;
}

static void winraw_test_press(winraw_input_t *input, unsigned mcode)
{
   unsigned bit = winraw_kb_bit(mcode);
   input->kb_keys[bit >> 3] |= (uint8_t)(1 << (bit & 7));
}

static void test_mouse_motion(void)
{
   static winraw_input_t input;
   static winraw_mouse_t mice[2];
   winraw_mouse_t *saved = g_mice;
   unsigned i;
   g_mice = mice;
   input.mouse_cnt = 2;
   for (i = 0; i < 2; i++)
      mice[i].hnd = (HANDLE)(uintptr_t)(i + 1);
   test_shift = winraw_wow64_shift();
   /* A run may mix individually delivered and ordinary deltas. The
    * first absolute point must remain for the regular handler. */
   {
      RAWINPUT reports[3];
      BYTE *next = (BYTE*)reports;
      memset(reports, 0, sizeof(reports));
      for (i = 0; i < 3; i++)
      {
         reports[i].header.dwType  = RIM_TYPEMOUSE;
         reports[i].header.dwSize  = sizeof(RAWINPUT);
         reports[i].header.hDevice = mice[0].hnd;
         reports[i].data.mouse.lLastX = 3;
      }
      reports[0].data.mouse.usFlags = MOUSE_MOVE_NOCOALESCE;
      reports[2].data.mouse.usFlags = MOUSE_MOVE_NOCOALESCE | MOUSE_MOVE_ABSOLUTE;
      CHECK(winraw_more_motion(&mice[0], &next, 3, 0, sizeof(void*)) == 2
            && next == (BYTE*)&reports[2]
            && retro_atomic_load_relaxed_int(&mice[0].dlt) == (int)VIDEO_POS_PACK(6, 0),
            "mixed relative reports or absolute boundary");
      retro_atomic_store_relaxed_int(&mice[0].dlt, 0);
   }
   test_bulk  = 2;
   winraw_drain(&input);
   CHECK(input.drained == 7, "mouse report count");
   CHECK(retro_atomic_load_relaxed_int(&mice[0].buttons), "lost click");
   CHECK(retro_atomic_load_relaxed_int(&mice[1].dlt)
         == (int)VIDEO_POS_PACK(6, -6), "mixed mice");
   CHECK(retro_atomic_load_relaxed_int(&mice[0].dlt)
         == (int)VIDEO_POS_PACK(32758, -32759), "motion after click");
   retro_atomic_store_relaxed_int(&mice[0].device, RETRO_DEVICE_LIGHTGUN);
   winraw_drain(&input);
   CHECK(retro_atomic_load_relaxed_int(&mice[0].dlt)
         == (int)VIDEO_POS_PACK(-1, 1), "lightgun last movement");
   test_bulk = 0;
   g_mice = saved;
}

int main(void)
{
   DWORD  main_tid = GetCurrentThreadId();
   HANDLE vt;
   HWND   raw_window;
   unsigned i;
   bool   raw_arrives = false;

   test_mouse_motion();
   vt_ready = CreateEventA(NULL, TRUE, FALSE, NULL);
   vt_quit  = CreateEventA(NULL, TRUE, FALSE, NULL);
   vt       = CreateThread(NULL, 0, video_thread, NULL, 0, NULL);
   WaitForSingleObject(vt_ready, 5000);
   if (!vt_window)
      printf("   note no display for a window: injected input is not checked\n");

   wr = (winraw_input_t*)init_on_video_thread();
   CHECK(wr != NULL, "init");
   if (!wr)
      return 1;
   CHECK(!wr->window, "init made the window");
   wr->kb_focus = true;
   CHECK(sizeof(wr->kb_keys) == WINRAW_KB_BYTES,
         "combined keyboard uses %u bytes", (unsigned)sizeof(wr->kb_keys));
   winraw_test_choices = 0;
   winraw_input_state(wr, NULL, NULL, NULL, 0, RETRO_DEVICE_MOUSE, 0, 0);
   CHECK(!winraw_test_choices, "mouse query resolved a keyboard");
   /* Identical low bytes in the three banks and the split Pause
    * sequence must remain independent in the combined keymap. */
   {
      RAWKEYBOARD kb = {0};
      kb.MakeCode = SC_NUMLOCK;
      winraw_take(wr, RIM_TYPEKEYBOARD, NULL, &kb);
      kb.Flags = RI_KEY_E0;
      winraw_take(wr, RIM_TYPEKEYBOARD, NULL, &kb);
      kb.Flags = RI_KEY_E1;
      winraw_take(wr, RIM_TYPEKEYBOARD, NULL, &kb);
      kb.MakeCode = 0x1d;
      winraw_take(wr, RIM_TYPEKEYBOARD, NULL, &kb);
      kb.MakeCode = SC_NUMLOCK;
      kb.Flags = 0;
      winraw_take(wr, RIM_TYPEKEYBOARD, NULL, &kb);
      kb.Flags = RI_KEY_E0 | RI_KEY_BREAK;
      winraw_take(wr, RIM_TYPEKEYBOARD, NULL, &kb);
      CHECK(winraw_kb_own_pressed(wr->kb_keys, SC_NUMLOCK)
            && !winraw_kb_own_pressed(wr->kb_keys, 0xe045)
            && winraw_kb_own_pressed(wr->kb_keys, 0xe145)
            && winraw_kb_own_pressed(wr->kb_keys, SC_PAUSE)
            && !winraw_kb_own_pressed(wr->kb_keys, SC_LAST),
            "combined keyboard mixed scan codes");
      memset(wr->kb_keys, 0, sizeof(wr->kb_keys));
      wr->kev_n = 0;
   }
   watched_queue = wr->kev;
   for (i = 1; i <= 3; i++)
   {
      seen_n = queue_copies = 0;
      wr->kev[0] = WINRAW_KEV_PACK(0x1e, true, RETROKMOD_SHIFT);
      wr->kev[1] = WINRAW_KEV_PACK(0x1e, false, 0);
      wr->kev[2] = WINRAW_KEV_PACK(0x30, true, 0);
      wr->kev_n = i;
      refill = wr;
      winraw_kev_deliver(wr);
      CHECK(seen_n == i && seen[0].down && seen[0].code == 0x1e
            && seen[0].mod == RETROKMOD_SHIFT
            && (i < 2 || (!seen[1].down && seen[1].code == 0x1e))
            && (i < 3 || seen[2].code == 0x30), "batch of %u changed", i);
      CHECK(i > 2 || !queue_copies, "copied a batch of %u", i);
      winraw_kev_deliver(wr);
      CHECK(seen_n == i + 2 && seen[i].code == 0x20 && seen[i + 1].code == 0x21,
            "lost events queued by the callback");
   }
   seen_n = 0;
   watched_queue = NULL;
   winraw_poll(wr);
   raw_window = wr->window;
   CHECK(raw_window && IsWindow(raw_window), "the first poll made no window");
   CHECK(GetWindowThreadProcessId(raw_window, NULL) == main_tid
         && main_tid != vt_tid && winraw_poll_owns_thread(),
         "the window belongs to thread %lu; the poll's is %lu, init's %lu",
         (unsigned long)GetWindowThreadProcessId(raw_window, NULL),
         (unsigned long)main_tid, (unsigned long)vt_tid);
   printf("   ok   init makes no window; the first poll does, on the polling thread\n");

   /* ---- left running across a video driver restart ---------------- */
   /* Read by the poll: yes. The joypad driver answers for itself. */
   CHECK(input_winraw.survives_video && input_winraw.survives_video(wr),
         "read by the poll, the driver does not say it survives a video restart");
   printf("   ok   survives a video driver restart: yes read by the poll\n");

   /* ---- injected keys, read in bulk by one poll ------------------ */
   if (vt_window)
   {
      unsigned long reads0;
      unsigned spins;

      /* does raw input for an injected key arrive here at all? */
      key(0x1E, true);
      for (spins = 0; spins < 100 && !winraw_kb_own_pressed(wr->kb_keys, 0x1E); spins++)
      {
         Sleep(5);
         winraw_poll(wr);
      }
      raw_arrives = winraw_kb_own_pressed(wr->kb_keys, 0x1E) != 0;
      key(0x1E, false);
      for (spins = 0; spins < 100 && winraw_kb_own_pressed(wr->kb_keys, 0x1E); spins++)
      {
         Sleep(5);
         winraw_poll(wr);
      }
      seen_n = 0;

      if (raw_arrives)
      {
         /* A, then B with shift held: six reports, nothing pumping on
          * this thread while they arrive */
         wr->drained = wr->by_message = 0;
         reads0      = wr->drain_reads;
         key(0x1E, true);
         key(0x1E, false);
         key(SC_LSHIFT, true);
         key(0x30, true);
         key(0x30, false);
         key(SC_LSHIFT, false);
         Sleep(150);
         CHECK(seen_n == 0 && !winraw_kb_own_pressed(wr->kb_keys, 0x30), "something was taken before the poll");

         winraw_poll(wr);

         CHECK(wr->drained == 6 && wr->by_message == 0,
               "%lu reports read in bulk and %lu as messages; 6 were injected",
               wr->drained, wr->by_message);
         CHECK(wr->drain_reads - reads0 == 1, "it took %lu bulk reads",
               wr->drain_reads - reads0);
         CHECK(seen_n == 6, "%u key events out of the poll", seen_n);
         CHECK(seen_n == 6
               &&  seen[0].down && seen[0].code == 0x1E      && !(seen[0].mod & RETROKMOD_SHIFT)
               && !seen[1].down && seen[1].code == 0x1E
               &&  seen[2].down && seen[2].code == SC_LSHIFT
               &&  seen[3].down && seen[3].code == 0x30      &&  (seen[3].mod & RETROKMOD_SHIFT)
               && !seen[4].down && seen[4].code == 0x30      &&  (seen[4].mod & RETROKMOD_SHIFT)
               && !seen[5].down && seen[5].code == SC_LSHIFT && !(seen[5].mod & RETROKMOD_SHIFT),
               "the key events are not the six injected, in order, with shift on the B");
         for (i = 0; i < seen_n; i++)
            CHECK(seen[i].tid == main_tid, "event %u was delivered on thread %lu, not the poll's",
                  i, (unsigned long)seen[i].tid);
         CHECK(wm_input_waiting() == 0, "reports read in bulk were left in the queue as messages");
         seen_n = 0;
         winraw_poll(wr);
         CHECK(seen_n == 0, "a second poll delivered them again");
         printf("   ok   six injected reports: one bulk read, none as a message, six key events from the poll, in order\n");

         /* ---- reports the pump gets to first --------------------- */
         {
            MSG msg;
            unsigned long reads0 = wr->drain_reads;
            wr->drained = wr->by_message = 0;
            key(0x2E, true);
            key(0x2E, false);
            key(0x2F, true);
            key(0x2F, false);
            key(0x31, true);
            key(0x31, false);
            Sleep(150);
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
               DispatchMessageA(&msg);
            CHECK(wr->by_message == 1 && wr->drained == 5
                  && wr->drain_reads - reads0 == 1,
                  "six reports met by the pump: %lu as messages, %lu in %lu bulk reads;"
                  " wanted 1, and 5 in 1", wr->by_message, wr->drained,
                  wr->drain_reads - reads0);
            CHECK(seen_n == 0, "their key events did not wait for the poll");
            winraw_poll(wr);
            CHECK(seen_n == 6
                  &&  seen[0].down && seen[0].code == 0x2E && !seen[1].down && seen[1].code == 0x2E
                  &&  seen[2].down && seen[2].code == 0x2F && !seen[3].down && seen[3].code == 0x2F
                  &&  seen[4].down && seen[4].code == 0x31 && !seen[5].down && seen[5].code == 0x31,
                  "the six did not come out of the poll in order (%u events)", seen_n);
            for (i = 0; i < seen_n; i++)
               CHECK(seen[i].tid == main_tid, "event %u was delivered off the polling thread", i);
            seen_n = 0;
            printf("   ok   six reports met by the pump: one from its message, five in one bulk read, in order\n");
         }

         /* ---- nothing waiting ------------------------------------ */
         {
            MSG msg;
            unsigned long empty0, reads0;
            Sleep(50);
            winraw_poll(wr);
            empty0 = wr->drain_empty;
            reads0 = wr->drain_reads;
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
               DispatchMessageA(&msg);
            CHECK(wr->drain_empty == empty0 && wr->drain_reads == reads0,
                  "a pump with nothing waiting made a read");
            winraw_poll(wr);
            CHECK(wr->drain_empty == empty0 + 1 && wr->drain_reads == reads0,
                  "a poll with nothing waiting made %lu reads, not one",
                  (wr->drain_empty - empty0) + (wr->drain_reads - reads0));
            printf("   ok   nothing waiting: a poll makes one read, a pump makes none\n");
         }

         /* ---- one read for both drivers --------------------------- */
         /* winraw_joypad's poll comes first and makes the read through
          * winraw_queue_read(); this driver's poll must not make a
          * second, and still hands on what the first one took. */
         {
            unsigned long total0;
            wr->drained = wr->by_message = 0;
            key(0x21, true);
            key(0x21, false);
            Sleep(150);
            total0 = wr->drain_reads + wr->drain_empty;
            winraw_queue_read();
            CHECK(wr->drained == 2 && winraw_kb_own_pressed(wr->kb_keys, 0x21) == 0 && seen_n == 0,
                  "the read made for the controller driver took %lu reports, delivered %u events",
                  wr->drained, seen_n);
            winraw_poll(wr);
            CHECK(wr->drain_reads + wr->drain_empty - total0 == 1,
                  "the two polls made %lu reads between them, not one",
                  wr->drain_reads + wr->drain_empty - total0);
            CHECK(seen_n == 2 && seen[0].down && seen[0].code == 0x21 && !seen[1].down,
                  "the poll did not hand on what that read took (%u events)", seen_n);
            seen_n = 0;
            total0 = wr->drain_reads + wr->drain_empty;
            winraw_poll(wr);
            CHECK(wr->drain_reads + wr->drain_empty - total0 == 1,
                  "the next poll, on its own, did not make its read");
            printf("   ok   one read for both drivers: made for the controller driver, not repeated by this poll\n");
         }

         /* ---- the wait on the queue ------------------------------- */
         /* The paused and unfocused loop waits on this thread's queue
          * (win32_display_server_idle_wait()). With reports waiting, a
          * wait for any input ends at once - and a controller sends a
          * thousand a second - so on this thread the wait leaves raw
          * input out, and then lasts its bound. */
         {
            DWORD t0, any_ms, bound_ms;
            key(0x22, true);
            Sleep(100);
            t0 = GetTickCount();
            MsgWaitForMultipleObjectsEx(0, NULL, 300, QS_ALLINPUT,
                  MWMO_INPUTAVAILABLE);
            any_ms = GetTickCount() - t0;
            t0 = GetTickCount();
            MsgWaitForMultipleObjectsEx(0, NULL, 300,
                  QS_ALLINPUT & ~(QS_RAWINPUT | QS_MOUSEMOVE), MWMO_INPUTAVAILABLE);
            bound_ms = GetTickCount() - t0;
            CHECK(any_ms < 100, "a wait for any input, with a report waiting, took %lu ms",
                  (unsigned long)any_ms);
            CHECK(bound_ms >= 250, "a wait that leaves raw input out, with a report"
                  " waiting, ended after %lu ms of 300", (unsigned long)bound_ms);
            key(0x22, false);
            Sleep(100);
            winraw_poll(wr);
            seen_n = 0;
            printf("   ok   the wait on the queue: a report waiting ends a wait for any input (%lu ms),"
                  " not one that leaves raw input out (%lu ms)\n",
                  (unsigned long)any_ms, (unsigned long)bound_ms);
         }

         /* ---- the frontend's pump on this thread ----------------- */
         {
            unsigned long reads0;
            CHECK(winraw_poll_owns_thread(), "the polling thread is not known as the one that is polled");
            wr->drained = wr->by_message = 0;
            key(0x10, true);
            key(0x10, false);
            key(0x11, true);
            key(0x11, false);
            key(0x12, true);
            key(0x12, false);
            /* a message that is not raw input, to see the pump still
             * dispatches those */
            PostMessageA(raw_window, WM_APP, 0, 0);
            Sleep(150);
            test_peeks = test_ranged_peeks = 0;
            frontend_pump();
            CHECK(test_peeks && !test_ranged_peeks,
                  "the pump left messages out with a range in %lu of %lu peeks,"
                  " which had Windows show the window as not responding",
                  test_ranged_peeks, test_peeks);
            {
               MSG probe;
               CHECK(!PeekMessageA(&probe, raw_window, WM_APP, WM_APP, PM_NOREMOVE),
                     "the pump left an ordinary message behind");
            }
            CHECK(wm_input_waiting() == 0, "the pump left raw input in the queue");
            CHECK(wr->by_message == 1 && wr->drained == 5 && seen_n == 0,
                  "the pump took %lu as messages, %lu in bulk, %u key events out early",
                  wr->by_message, wr->drained, seen_n);
            reads0 = wr->drain_reads;
            winraw_poll(wr);
            CHECK(wr->drain_reads == reads0,
                  "the poll after the pump found %lu reports to read",
                  wr->drain_reads - reads0);
            CHECK(seen_n == 6 && seen[0].code == 0x10 && seen[2].code == 0x11
                  && seen[4].code == 0x12 && !seen[5].down,
                  "the six did not come out of the poll in order (%u events)", seen_n);
            seen_n = 0;
            printf("   ok   the frontend's pump on this thread: every message, no range; one report as a message, five in bulk, keys out of the poll\n");
         }
      }
      else
         printf("   note an injected key did not arrive as raw input here: the bulk read is not checked\n");
   }

   /* ---- a controller's report in a bulk read --------------------- */
   {
      test_shift    = winraw_wow64_shift();
      hid_taken     = 0;
      hid_following = 0;
      test_bulk     = 1;
      winraw_drain(NULL);
      test_bulk     = 0;
      CHECK(hid_taken == 3 && hid_taken_size == 14 && hid_following == 1,
            "only the first record has a same-device successor: %u, %lu, %u",
            hid_taken, (unsigned long)hid_taken_size, hid_following);
   }

   /* ---- modifiers ------------------------------------------------ */
   {
      published_mods = RETROKMOD_CTRL | RETROKMOD_NUMLOCK;
      memset(wr->kb_keys, 0, sizeof(wr->kb_keys));
      CHECK(winraw_held_mods(wr) == RETROKMOD_NUMLOCK,
            "nothing held: %#x", winraw_held_mods(wr));
      winraw_test_press(wr, SC_RSHIFT);
      winraw_test_press(wr, SC_RALT);
      winraw_test_press(wr, SC_LSUPER);
      CHECK(winraw_held_mods(wr) == (RETROKMOD_SHIFT | RETROKMOD_ALT
               | RETROKMOD_META | RETROKMOD_NUMLOCK),
            "right shift, right alt and a windows key held: %#x", winraw_held_mods(wr));
      memset(wr->kb_keys, 0, sizeof(wr->kb_keys));
      published_mods = 0;
      printf("   ok   modifiers: held keys from the key table, toggles from the published value\n");
   }

   /* ---- focus, read once a poll ---------------------------------- */
   {
      static const uint16_t key  = RETROK_a;
      static const uint8_t  bind = RARCH_FIRST_META_KEY;
      uint32_t down              = 0;

      retro_atomic_store_release_int(&winraw_focus_flag, 1);
      winraw_poll(wr);
      winraw_test_press(wr, rarch_keysym_lut[RETROK_a]);
      winraw_keys_down(wr, 0, &key, &bind, 1, &down);
      CHECK(down == 1, "a key held with the window focused is not down");
      /* the focus goes between polls: the frame goes by its poll's */
      retro_atomic_store_release_int(&winraw_focus_flag, 0);
      down = 0;
      winraw_keys_down(wr, 0, &key, &bind, 1, &down);
      CHECK(down == 1, "a frame read two focus values");
      /* ... and the next poll by the new one */
      winraw_poll(wr);
      down = 0;
      winraw_keys_down(wr, 0, &key, &bind, 1, &down);
      CHECK(down == 0, "the poll after the focus went still had it");
      memset(wr->kb_keys, 0, sizeof(wr->kb_keys));
      printf("   ok   focus: read once a poll, and the frame goes by it\n");
   }

   /* ---- focus left unfocused by a restart ------------------------ */
   /* A video driver restart can leave the focus flag unfocused with
    * the main window in front, and no message comes to put it right:
    * the window is asked when the flag says unfocused. */
   if (vt_window && GetForegroundWindow() == vt_window)
   {
      static const uint16_t key  = RETROK_a;
      static const uint8_t  bind = RARCH_FIRST_META_KEY;
      uint32_t down              = 0;

      retro_atomic_store_release_int(&winraw_focus_flag, 0);
      stub_video_window = vt_window;
      winraw_poll(wr);
      winraw_test_press(wr, rarch_keysym_lut[RETROK_a]);
      winraw_keys_down(wr, 0, &key, &bind, 1, &down);
      CHECK(down == 1, "the main window in front, a stale unfocused flag kept the key");
      CHECK(!retro_atomic_load_acquire_int(&winraw_focus_flag),
            "the poll wrote the flag the window procedure owns");
      /* a main window that is not in front stays unfocused */
      stub_video_window = raw_window;
      winraw_poll(wr);
      down = 0;
      winraw_keys_down(wr, 0, &key, &bind, 1, &down);
      CHECK(down == 0, "a main window not in front was taken as focused");
      stub_video_window = NULL;
      memset(wr->kb_keys, 0, sizeof(wr->kb_keys));
      printf("   ok   focus: a stale unfocused flag with the main window in front\n");
   }
   else
      printf("   note no foreground window: the stale focus lane is not checked\n");

   /* ---- a screen's own window in front --------------------------- */
   /* The main window has lost the focus to it: game keys and hotkeys
    * keep coming, the mouse stays the main window's */
   {
      static const uint16_t keys[2]  = { RETROK_a, RETROK_a };
      static const uint8_t  binds[2] = { 0, RARCH_FIRST_META_KEY };
      uint32_t down                  = 0;

      retro_atomic_store_release_int(&winraw_focus_flag, 0);
      stub_video_window = raw_window;
      stub_screen_focus = true;
      winraw_poll(wr);
      winraw_test_press(wr, rarch_keysym_lut[RETROK_a]);
      winraw_keys_down(wr, 0, keys, binds, 2, &down);
      CHECK(down == 3, "a screen's own window in front: keys %#x, not 0x3", down);
      CHECK(!wr->focus, "a screen's own window in front took the mouse");
      /* and none of RetroArch's windows in front */
      stub_screen_focus = false;
      winraw_poll(wr);
      winraw_test_press(wr, rarch_keysym_lut[RETROK_a]);
      down = 0;
      winraw_keys_down(wr, 0, keys, binds, 2, &down);
      CHECK(down == 0, "no window of RetroArch's in front: keys %#x", down);
      stub_video_window = NULL;
      memset(wr->kb_keys, 0, sizeof(wr->kb_keys));
      printf("   ok   focus: keys with a screen's own window in front\n");
   }

   /* ---- touches -------------------------------------------------- */
   /* Handed on by the main window's procedure and a screen's own
    * window's, on the video thread: each touch is published at the
    * poll in the window it went down in, in that window's client
    * coordinates, down, earliest first, until it is lifted. */
   if (vt_window && vt_screen)
   {
      POINT main_pt   = { 30, 40 };
      POINT screen_pt = { 12, 20 };
      POINT moved, far_pt;
      RECT  area;

      GetClientRect(vt_screen, &area);
      MapWindowPoints(vt_screen, NULL, (POINT*)&area, 2);
      stub_screen_area  = area;
      stub_screen_gen   = 7;
      stub_video_window = vt_window;
      ClientToScreen(vt_window, &main_pt);
      ClientToScreen(vt_screen, &screen_pt);

      SendMessageA(vt_window, WM_POINTERDOWN, MAKEWPARAM(5, 0),
            MAKELPARAM(main_pt.x, main_pt.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 1 && pub_touch_pos[0] == VIDEO_POS_PACK(30, 40)
            && pub_touch_win[0].window == 0 && pub_touch_down == 1,
            "a touch in the main window: %u published, the first at %d,%d"
            " in window %u", pub_touch_n, VIDEO_POS_X(pub_touch_pos[0]),
            VIDEO_POS_Y(pub_touch_pos[0]), pub_touch_win[0].window);

      SendMessageA(vt_screen, WM_POINTERDOWN, MAKEWPARAM(6, 0),
            MAKELPARAM(screen_pt.x, screen_pt.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 2 && pub_touch_down == 3
            && pub_touch_pos[0] == VIDEO_POS_PACK(30, 40)
            && pub_touch_pos[1] == VIDEO_POS_PACK(12, 20)
            && pub_touch_win[1].window == 1
            && pub_touch_win[1].generation == 7,
            "a second touch, in a screen's own window: %u published, the"
            " second at %d,%d in window %u (generation %u)", pub_touch_n,
            VIDEO_POS_X(pub_touch_pos[1]), VIDEO_POS_Y(pub_touch_pos[1]),
            pub_touch_win[1].window, pub_touch_win[1].generation);

      moved.x = screen_pt.x + 3;
      moved.y = screen_pt.y + 5;
      SendMessageA(vt_screen, WM_POINTERUPDATE, MAKEWPARAM(6, 0),
            MAKELPARAM(moved.x, moved.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 2 && pub_touch_pos[1] == VIDEO_POS_PACK(15, 25)
            && pub_touch_win[1].window == 1,
            "the screen window's touch moved: at %d,%d in window %u",
            VIDEO_POS_X(pub_touch_pos[1]), VIDEO_POS_Y(pub_touch_pos[1]),
            pub_touch_win[1].window);

      /* its window remade: it stays where it was */
      stub_screen_gen = 8;
      far_pt.x        = moved.x + 10;
      far_pt.y        = moved.y + 10;
      SendMessageA(vt_screen, WM_POINTERUPDATE, MAKEWPARAM(6, 0),
            MAKELPARAM(far_pt.x, far_pt.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 2 && pub_touch_pos[1] == VIDEO_POS_PACK(15, 25)
            && pub_touch_win[1].generation == 7,
            "a touch whose window was remade moved to %d,%d",
            VIDEO_POS_X(pub_touch_pos[1]), VIDEO_POS_Y(pub_touch_pos[1]));
      stub_screen_gen = 7;

      SendMessageA(vt_window, WM_POINTERUP, MAKEWPARAM(5, 0),
            MAKELPARAM(main_pt.x, main_pt.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 1 && pub_touch_win[0].window == 1
            && pub_touch_pos[0] == VIDEO_POS_PACK(15, 25),
            "the main window's touch lifted: %u left, in window %u",
            pub_touch_n, pub_touch_win[0].window);

      /* a new touch takes the slot freed, ahead of the one still down,
       * and is still published after it */
      SendMessageA(vt_window, WM_POINTERDOWN, MAKEWPARAM(7, 0),
            MAKELPARAM(main_pt.x, main_pt.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 2 && pub_touch_down == 3
            && pub_touch_pos[0] == VIDEO_POS_PACK(15, 25)
            && pub_touch_win[0].window == 1
            && pub_touch_pos[1] == VIDEO_POS_PACK(30, 40)
            && pub_touch_win[1].window == 0,
            "earliest first: %u published, the first at %d,%d in window %u",
            pub_touch_n, VIDEO_POS_X(pub_touch_pos[0]),
            VIDEO_POS_Y(pub_touch_pos[0]), pub_touch_win[0].window);
      SendMessageA(vt_window, WM_POINTERUP, MAKEWPARAM(7, 0),
            MAKELPARAM(main_pt.x, main_pt.y));

      SendMessageA(vt_screen, WM_POINTERUP, MAKEWPARAM(6, 0),
            MAKELPARAM(moved.x, moved.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 0, "all lifted: %u left", pub_touch_n);

      /* its window gone from under a resting finger: no lift comes,
       * only the capture taken away */
      SendMessageA(vt_screen, WM_POINTERDOWN, MAKEWPARAM(9, 0),
            MAKELPARAM(screen_pt.x, screen_pt.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 1 && pub_touch_win[0].window == 1,
            "a touch in a screen's own window: %u published", pub_touch_n);
      SendMessageA(vt_screen, WM_POINTERCAPTURECHANGED, MAKEWPARAM(9, 0), 0);
      winraw_poll(wr);
      CHECK(pub_touch_n == 0, "a touch whose window lost it: %u left",
            pub_touch_n);
      SendMessageA(vt_screen, WM_POINTERUP, MAKEWPARAM(9, 0),
            MAKELPARAM(screen_pt.x, screen_pt.y));

      /* a second down for an id still held, no lift between: a new touch */
      SendMessageA(vt_screen, WM_POINTERDOWN, MAKEWPARAM(10, 0),
            MAKELPARAM(screen_pt.x, screen_pt.y));
      SendMessageA(vt_window, WM_POINTERDOWN, MAKEWPARAM(10, 0),
            MAKELPARAM(main_pt.x, main_pt.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 1 && pub_touch_win[0].window == 0
            && pub_touch_pos[0] == VIDEO_POS_PACK(30, 40),
            "a second down for a touch held: %u published, the first at"
            " %d,%d in window %u", pub_touch_n, VIDEO_POS_X(pub_touch_pos[0]),
            VIDEO_POS_Y(pub_touch_pos[0]), pub_touch_win[0].window);
      SendMessageA(vt_window, WM_POINTERUP, MAKEWPARAM(10, 0),
            MAKELPARAM(main_pt.x, main_pt.y));
      winraw_poll(wr);
      CHECK(pub_touch_n == 0, "lifted again: %u left", pub_touch_n);

      /* the mice listed, a frame each */
      if (wr->mouse_cnt)
         CHECK(pub_frame_n == (wr->mouse_cnt < MAX_USERS
                  ? wr->mouse_cnt : MAX_USERS)
               && !(pub_frame_flags & INPUT_POINTERS_TOUCH_SLOTS),
               "%u frames for %u mice (flags %#x)", pub_frame_n,
               wr->mouse_cnt, pub_frame_flags);
      /* no raw mouse: a touch is still read */
      {
         unsigned mice = wr->mouse_cnt;
         wr->mouse_cnt = 0;
         SendMessageA(vt_window, WM_POINTERDOWN, MAKEWPARAM(8, 0),
               MAKELPARAM(main_pt.x, main_pt.y));
         winraw_poll(wr);
         CHECK(pub_frame_n == 1 && !pub_frame0.buttons && !pub_frame0.rel
               && pub_touch_n == 1
               && pub_touch_pos[0] == VIDEO_POS_PACK(30, 40),
               "no raw mouse: %u frames (buttons %u), %u touches",
               pub_frame_n, (unsigned)pub_frame0.buttons, pub_touch_n);
         /* the frame stands for no pointer and aims no lightgun: with
          * no touch down, those read 0 rather than the window's corner */
         CHECK((pub_frame_flags & (INPUT_POINTERS_TOUCH_SLOTS
                     | INPUT_POINTERS_GUN_AT_TOUCH))
               == (INPUT_POINTERS_TOUCH_SLOTS | INPUT_POINTERS_GUN_AT_TOUCH),
               "no raw mouse: the frame's flags %#x", pub_frame_flags);
         SendMessageA(vt_window, WM_POINTERUP, MAKEWPARAM(8, 0),
               MAKELPARAM(main_pt.x, main_pt.y));
         winraw_poll(wr);
         wr->mouse_cnt = mice;
      }

      memset(&stub_screen_area, 0, sizeof(stub_screen_area));
      stub_video_window = NULL;
      printf("   ok   touches: in the main window and a screen's own, moved, lifted, earliest first, window lost, down again, with no raw mouse\n");
   }
   else
   {
      /* the keys above went to a window: one to touch is made beside it */
      CHECK(!vt_window, "a main window and no screen's own window to touch");
      printf("   note no window to touch: touches are not checked\n");
   }

   /* ---- free ----------------------------------------------------- */
   winraw_free(wr);
   CHECK(!IsWindow(raw_window), "free left the window");
   CHECK(!winraw_poll_owns_thread(), "free left the thread marked as read by the poll");
   /* a read made for the controller driver with no keyboard and mouse
    * driver there: nothing to take, nothing to touch */
   winraw_queue_read();
   winraw_queue_was_read = false;
   printf("   ok   free: the window is gone, the thread's mark with it\n");

   /* ---- restarted, as it is with every video driver restart ------ */
   {
      DWORD t0 = GetTickCount();
      unsigned ok = 0;
      for (i = 0; i < 20; i++)
      {
         HWND w;
         wr = (winraw_input_t*)init_on_video_thread();
         if (!wr)
            break;
         winraw_poll(wr);
         w = wr->window;
         if (w && GetWindowThreadProcessId(w, NULL) == main_tid)
         {
            winraw_free(wr);
            if (!IsWindow(w))
               ok++;
         }
         else
            winraw_free(wr);
      }
      CHECK(ok == 20, "%u of 20 restarts made their window on the polling thread and took it down", ok);
      printf("   ok   20 restarts: each window made by the poll, each gone after free (%lu ms)\n",
            (unsigned long)(GetTickCount() - t0));
   }

   SetEvent(vt_quit);
   WaitForSingleObject(vt, 5000);

   /* ---- video not threaded: everything on the one thread ---------- */
   /* The focused window, the driver's start, the pump and the poll are
    * all this thread's, as they are without threaded video. */
   {
      WNDCLASSA wc;
      HWND top;

      memset(&wc, 0, sizeof(wc));
      wc.lpfnWndProc   = plain_proc;
      wc.hInstance     = GetModuleHandleA(NULL);
      wc.lpszClassName = "winraw-poll-test-same";
      RegisterClassA(&wc);
      top = CreateWindowExA(0, wc.lpszClassName, "t",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 10, 10, 200, 100,
            NULL, NULL, wc.hInstance, NULL);
      wr  = (winraw_input_t*)winraw_init("null");
      CHECK(wr != NULL, "init on the polling thread");
      if (top && wr && raw_arrives)
      {
         SetForegroundWindow(top);
         SetFocus(top);
         frontend_pump();
         winraw_poll(wr);
         CHECK(wr->window && GetWindowThreadProcessId(wr->window, NULL) == main_tid,
               "the window is not this thread's");
         seen_n = 0;
         key(0x1E, true);
         key(0x1E, false);
         PostMessageA(top, WM_APP, 0, 0);
         Sleep(150);
         test_peeks = test_ranged_peeks = 0;
         frontend_pump();
         CHECK(test_peeks && !test_ranged_peeks,
               "with the main window on the polling thread the pump left messages"
               " out with a range in %lu of %lu peeks", test_ranged_peeks, test_peeks);
         CHECK(wr->by_message == 1 && wr->drained == 1 && seen_n == 0,
               "on the one thread the pump took %lu as messages, %lu in bulk",
               wr->by_message, wr->drained);
         winraw_poll(wr);
         CHECK(wr->drained == 1 && wr->by_message == 1 && seen_n == 2
               && seen[0].down && seen[0].code == 0x1E && !seen[1].down,
               "on the one thread: %lu read in bulk, %lu as messages, %u events",
               wr->drained, wr->by_message, seen_n);
         seen_n = 0;
         printf("   ok   video not threaded: window, pump and poll on one thread, the pump takes every message\n");
      }
      if (wr)
         winraw_free(wr);
      if (top)
         DestroyWindow(top);
   }

   if (failures)
   {
      printf("FAIL winraw_poll_test: %u\n", failures);
      return 1;
   }
   printf("PASS winraw_poll_test%s\n", raw_arrives ? "" : " (without injected input)");
   return 0;
}
