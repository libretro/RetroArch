/* Drive the browser callbacks and synchronous poll under node. */
#include <emscripten/html5.h>
#include <string.h>

static EmscriptenGamepadEvent web_events[3];
static int web_missing = -1;
static int web_count;
static void *web_token;
static em_gamepad_callback_func web_connect_cb;
static em_gamepad_callback_func web_disconnect_cb;
static int web_fail_disconnect;
static unsigned web_rumble_calls;
static unsigned web_syncs;
static unsigned web_samples;
static unsigned web_reads[3];

static EMSCRIPTEN_RESULT web_status(int port, EmscriptenGamepadEvent *ev)
{
   if (port >= 0 && port < 3)
      web_reads[port]++;
   if (port == web_missing || port < 0 || port >= 3)
      return EMSCRIPTEN_RESULT_NO_DATA;
   *ev = web_events[port];
   return EMSCRIPTEN_RESULT_SUCCESS;
}

#undef emscripten_set_gamepadconnected_callback
#undef emscripten_set_gamepaddisconnected_callback
#define emscripten_set_gamepadconnected_callback(a,b,c) \
   (web_token = (a), web_connect_cb = (c), EMSCRIPTEN_RESULT_SUCCESS)
#define emscripten_set_gamepaddisconnected_callback(a,b,c) \
   (web_fail_disconnect ? EMSCRIPTEN_RESULT_NOT_SUPPORTED : \
   (web_disconnect_cb = (c), EMSCRIPTEN_RESULT_SUCCESS))
#define emscripten_get_num_gamepads() web_count
#define emscripten_sample_gamepad_data() (web_samples++, EMSCRIPTEN_RESULT_SUCCESS)
#define emscripten_get_gamepad_status web_status
#undef EM_ASM
#define EM_ASM(...) ((void)web_rumble_calls++)
#define input_autoconfigure_connect web_test_connect
#define input_autoconfigure_disconnect web_test_disconnect
#include "../../../input/drivers_joypad/rwebpad_joypad.c"
#undef input_autoconfigure_connect
#undef input_autoconfigure_disconnect

bool web_test_connect(const char *name, const char *display_name,
      const char *phys, const char *driver, unsigned port,
      unsigned vid, unsigned pid)
{ return true; }

bool web_test_disconnect(unsigned port, const char *name)
{ return true; }

#include "bridge_view.h"

/* The frontend's browser thread runs inline here. */
void platform_emscripten_run_on_browser_thread_sync(void (*func)(void*),
      void *data)
{ web_syncs++; func(data); }

int main(void)
{
   static const double values[] = { 0.0, 1.0, -1.0, 0.5, -0.5, 2.0, -2.0,
      0.000015, -0.000015, 0.99999 };
   unsigned n, i, bad = 0;

   if (!rwebpad_joypad_init(NULL))
      return 1;
   web_samples = 0;
   rwebpad_joypad_poll();
   if (web_syncs || web_samples)
      bad++;
   for (i = 0; i < 3; i++)
   {
      EmscriptenGamepadEvent event = {0};
      event.index = i;
      strcpy(event.id, "Web pad");
      event.numButtons = 1;
      event.digitalButton[0] = EM_TRUE;
      rwebpad_gamepad_cb(EMSCRIPTEN_EVENT_GAMEPADCONNECTED, &event, web_token);
      event.id[0] = 0;
      if (strcmp(rwebpad_joypad_name(i), "Web pad") || !rwebpad_joypad_button(i, 0))
         bad++;
      web_events[i].index = i;
      strcpy(web_events[i].id, "Web pad");
   }
   for (n = 0; n < 4000; n++)
   {
      unsigned pad                 = n % 3;
      EmscriptenGamepadEvent *ev   = &web_events[pad];

      /* as many as a pad may say it has, and past what the event holds */
      ev->numButtons      = (int)(bv_rand() % 80);
      ev->numAxes         = (int)(bv_rand() % 80);
      for (i = 0; i < 64; i++)
      {
         ev->digitalButton[i] = (bv_rand() & 1) ? EM_TRUE : EM_FALSE;
         ev->axis[i]          = (bv_rand() & 1)
            ? values[bv_rand() % (sizeof(values) / sizeof(values[0]))]
            : ((double)(int)(bv_rand() % 20001) - 10000.0) / 10000.0;
      }
      rwebpad_joypad_poll();
      for (i = 0; i < 80; i++)
      {
         int want = (i < (unsigned)ev->numButtons && i < 64
               && ev->digitalButton[i]);
         if ((rwebpad_joypad.button(pad, (uint16_t)i) != 0) != want)
            bad++;
      }
      for (i = 0; i < 70; i++)
      {
         int16_t want = (i < (unsigned)ev->numAxes && i < 64)
            ? (int16_t)(CLAMPDOUBLE(ev->axis[i]) * 0x7FFF) : 0;
         if ((int16_t)(rwebpad_joypad.axis(pad, AXIS_POS(i))
                  + rwebpad_joypad.axis(pad, AXIS_NEG(i))) != want)
            bad++;
      }
      bad += bv_compare(&rwebpad_joypad, pad);
      bad += bv_compare_view(&rwebpad_joypad, pad);
   }

   /* a pad gone, and a port past the pads the driver keeps, have no
    * buttons, whatever the copy handed in held */
   {
      input_bits_t bits;
      web_events[1].numAxes = 64;
      web_events[1].axis[63] = -1.0;
      web_events[1].numButtons = 1;
      web_events[1].digitalButton[0] = EM_TRUE;
      rwebpad_joypad_poll();
      web_missing = 1;
      web_events[0].numAxes = 0;
      web_events[0].numButtons = 0;
      rwebpad_joypad_poll();
      if (!rwebpad_joypad_button(1, 0)
            || rwebpad_joypad_axis(1, AXIS_NEG(63)) != -32767)
         bad++;
      rwebpad_joypad_set_rumble(1, RETRO_RUMBLE_STRONG, 123);
      rwebpad_gamepad_cb(EMSCRIPTEN_EVENT_GAMEPADDISCONNECTED, &web_events[1], web_token);
      memset(&bits, 0xff, sizeof(bits));
      rwebpad_joypad_get_buttons(1, &bits);
      for (i = 0; i < 256; i++)
         if (BIT256_GET(bits, i))
            bad++;
      memset(&bits, 0xff, sizeof(bits));
      rwebpad_joypad_get_buttons(DEFAULT_MAX_PADS, &bits);
      for (i = 0; i < 256; i++)
         if (BIT256_GET(bits, i))
            bad++;
   }

   web_events[1].numAxes = 0;
   web_events[1].numButtons = 0;
   rwebpad_gamepad_cb(EMSCRIPTEN_EVENT_GAMEPADCONNECTED, &web_events[1], web_token);
   if (rwebpad_joypad_button(1, 0) || rwebpad_joypad_axis(1, AXIS_NEG(63)))
      bad++;

   web_missing = -1;
   rwebpad_joypad_poll();
   if (web_rumble_calls)
      bad++;
   rwebpad_joypad_set_rumble(1, RETRO_RUMBLE_WEAK, 123);
   rwebpad_joypad_poll();
   rwebpad_joypad_set_rumble(1, RETRO_RUMBLE_WEAK, 0);
   rwebpad_joypad_poll();
   rwebpad_joypad_poll();
   if (web_rumble_calls != 2)
      bad++;

   for (i = 0; i < 3; i++)
      rwebpad_gamepad_cb(EMSCRIPTEN_EVENT_GAMEPADDISCONNECTED, &web_events[i], web_token);
   web_syncs = web_samples = 0;
   memset(web_reads, 0, sizeof(web_reads));
   rwebpad_joypad_poll();
   if (web_syncs || web_samples)
      bad++;

   /* Repeated notifications for a sparse slot must not leave a phantom pad. */
   for (i = 0; i < 2; i++)
      rwebpad_gamepad_cb(EMSCRIPTEN_EVENT_GAMEPADCONNECTED, &web_events[2], web_token);
   rwebpad_joypad_poll();
   if (web_syncs != 1 || web_samples != 1 || web_reads[0] || web_reads[1]
         || web_reads[2] != 1 || !rwebpad_joypad_query_pad(2))
      bad++;
   rwebpad_gamepad_cb(EMSCRIPTEN_EVENT_GAMEPADDISCONNECTED, &web_events[2], web_token);
   rwebpad_joypad_poll();
   if (web_syncs != 1 || web_samples != 1 || rwebpad_joypad_query_pad(2))
      bad++;

   {
      void *old_token = web_token;
      em_gamepad_callback_func old_cb = web_connect_cb;
      web_events[2].connected = true;
      web_events[2].numButtons = 1;
      web_events[2].digitalButton[0] = EM_TRUE;
      web_count = 3;
      old_cb(EMSCRIPTEN_EVENT_GAMEPADCONNECTED, &web_events[2], old_token);
      rwebpad_joypad_set_rumble(2, RETRO_RUMBLE_STRONG, 100);
      rwebpad_joypad_destroy();
      if (web_connect_cb || web_disconnect_cb || rwebpad_joypad_query_pad(2))
         bad++;
      web_fail_disconnect = 1;
      if (rwebpad_joypad_init(NULL) || web_connect_cb || web_disconnect_cb)
         bad++;
      web_fail_disconnect = 0;
      if (!rwebpad_joypad_init(NULL) || !rwebpad_joypad_button(2, 0))
         bad++;
      old_cb(EMSCRIPTEN_EVENT_GAMEPADCONNECTED, &web_events[0], old_token);
      rwebpad_joypad_poll();
      if (rwebpad_joypad_query_pad(0) || web_rumble_calls != 2)
         bad++;
      rwebpad_joypad_destroy();
   }

   if (bad)
   {
      printf("FAIL rwebpad_checked_test: %u disagreements\n", bad);
      return 1;
   }
   printf("PASS rwebpad_checked_test: 4000 random pads; what the bridge would"
         " read is what the driver says\n");
   return 0;
}
