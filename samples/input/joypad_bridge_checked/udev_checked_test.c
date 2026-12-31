/* The udev joypad driver, held to what the snapshot bridge assumes of
 * a driver it serves (see bridge_view.h). The driver source is
 * included for its pad table, which is filled here by hand: no
 * device is opened. */
#include "../../../input/drivers_joypad/udev_joypad.c"

/* the frontend's; the user's list is the settings', here none */
bool input_device_ignored(uint16_t vid, uint16_t pid)
{ return input_ignore_devices_check(NULL, vid, pid); }

#include "bridge_view.h"

static int check_layout(void)
{
   struct udev_joypad pad = {0};
   unsigned long keys[NBITS(KEY_MAX)] = {0};
   unsigned long axes[NBITS(ABS_MAX)] = {0};
   unsigned i, bits = CHAR_BIT * sizeof(unsigned long);
   for (i = 0; i < ARRAY_SIZE(linux_xpad_buttons); i++)
   {
      unsigned code = linux_xpad_buttons[i];
      keys[code / bits] |= 1UL << (code % bits);
      pad.button_bind[code] = i;
   }
   for (i = 0; i < ARRAY_SIZE(linux_xpad_axes); i++)
   {
      unsigned code = linux_xpad_axes[i];
      axes[code / bits] |= 1UL << (code % bits);
      if (i < 6)
      {
         pad.axis_map[code].range = 1;
         pad.axis_map[code].index = i;
      }
   }
   if (!udev_matches_xpad(&pad, 11, 6, keys, axes)
         || udev_matches_xpad(&pad, 12, 6, keys, axes))
      return 1;
   pad.button_bind[BTN_X] = 3;
   if (udev_matches_xpad(&pad, 11, 6, keys, axes))
      return 1;
   pad.button_bind[BTN_X] = 2;
   axes[0] &= ~(1UL << ABS_HAT0Y);
   return udev_matches_xpad(&pad, 11, 6, keys, axes);
}

int main(void)
{
   unsigned n, i, bad = check_layout();

   for (n = 0; n < 4000; n++)
   {
      struct udev_joypad *pad = &udev_pads[n % 3];

      pad->fd      = 1; /* as a connected pad has one */
      memset(&pad->view.buttons, 0, sizeof(pad->view.buttons));
      pad->view.buttons.data[0] = bv_rand();
      pad->view.buttons.data[1] = bv_rand();
      for (i = 0; i < INPUT_PAD_VIEW_HATS; i++)
      {
         int x = (int)(bv_rand() % 3) - 1;
         int y = (int)(bv_rand() % 3) - 1;
         udev_joypad_hat_event(pad, 2 * i, x);
         udev_joypad_hat_event(pad, 2 * i + 1, y);
         if (udev_joypad_button(n % 3, HAT_MAP(i, HAT_LEFT_MASK)) != (x < 0)
               || udev_joypad_button(n % 3, HAT_MAP(i, HAT_RIGHT_MASK)) != (x > 0)
               || udev_joypad_button(n % 3, HAT_MAP(i, HAT_UP_MASK)) != (y < 0)
               || udev_joypad_button(n % 3, HAT_MAP(i, HAT_DOWN_MASK)) != (y > 0))
            bad++;
      }
      for (i = 0; i < NUM_AXES; i++)
      {
         unsigned r = bv_rand() % 8;
         int16_t value = (r == 0) ? 0
                       : (r == 1) ? 0x7fff
                       : (r == 2) ? -0x7fff
                       : (r == 3) ? (int16_t)-0x8000
                       : (int16_t)bv_rand();
         udev_joypad_store_axis(pad, i, value);
         if (udev_joypad_axis(n % 3, AXIS_NEG(i)) != (value < 0 ? value : 0)
               || udev_joypad_axis(n % 3, AXIS_POS(i)) != (value > 0 ? value : 0))
            bad++;
      }
      bad += bv_compare(&udev_joypad, n % 3);
      bad += bv_compare_view(&udev_joypad, n % 3);
   }

   /* Z and RZ start at minimum. Only their first reports decide
    * whether the initial sample came from a centred stick. */
   {
      struct udev_joypad *pad = &udev_pads[0];
      struct input_absinfo info = {0};
      info.minimum = info.value = -32767;
      info.maximum = 32768;
      udev_joypad_bind_axis(pad, ABS_Z, 15, &info);
      udev_joypad_bind_axis(pad, ABS_RZ, 16, &info);
      if (pad->view.axes[15] || udev_joypad_axis(0, AXIS_NEG(16)))
         bad++;
      udev_joypad_axis_event(pad, ABS_Z, 0);
      udev_joypad_axis_event(pad, ABS_RZ, -32767);
      udev_joypad_axis_event(pad, ABS_Z, -12000);
      udev_joypad_axis_event(pad, ABS_RZ, 0);
      if (pad->view.axes[15] != -12000
            || udev_joypad_axis(0, AXIS_NEG(15)) != -12000
            || udev_joypad_axis(0, AXIS_POS(16)) != 16383)
         bad++;
   }

   /* A touchpad node's events, as a DualSense's sends them: 0..1919
    * across, 0..1079 down; two slots; the click a button */
   {
      struct udev_joypad *pad = &udev_pads[0];
      const input_pad_view_t *view;
      unsigned before = bad;
      pad->touch_min[0]  = 0;  pad->touch_span[0] = 1919;
      pad->touch_min[1]  = 0;  pad->touch_span[1] = 1079;
      pad->touch_slot    = 0;
      pad->view.touch_down = 0;
      pad->view.touchpad = true;
      udev_touch_event(pad, EV_ABS, ABS_MT_SLOT, 1);
      udev_touch_event(pad, EV_ABS, ABS_MT_TRACKING_ID, 7);
      udev_touch_event(pad, EV_ABS, ABS_MT_POSITION_X, 1919);
      udev_touch_event(pad, EV_ABS, ABS_MT_POSITION_Y, 0);
      udev_touch_event(pad, EV_SYN, SYN_REPORT, 0);
      view = udev_joypad.view(0);
      if (!view || !view->touchpad || view->touch_down != 2
            || (int16_t)(view->touch[1] & 0xffff) != 0x7fff
            || (int16_t)(view->touch[1] >> 16) != -0x7fff)
         bad++;
      udev_touch_event(pad, EV_ABS, ABS_MT_SLOT, 0);
      udev_touch_event(pad, EV_ABS, ABS_MT_TRACKING_ID, 8);
      udev_touch_event(pad, EV_ABS, ABS_MT_POSITION_X, 959);
      udev_touch_event(pad, EV_ABS, ABS_MT_POSITION_Y, 539);
      udev_touch_event(pad, EV_KEY, BTN_LEFT, 1);
      if (view->touch_down != (3 | INPUT_PAD_TOUCH_PRESS)
            || (int16_t)(view->touch[0] & 0xffff) < -40
            || (int16_t)(view->touch[0] & 0xffff) > 40
            || (int16_t)(view->touch[0] >> 16) < -40
            || (int16_t)(view->touch[0] >> 16) > 40)
         bad++;
      /* a slot past the second is not one of ours; lifting works */
      udev_touch_event(pad, EV_ABS, ABS_MT_SLOT, 5);
      udev_touch_event(pad, EV_ABS, ABS_MT_TRACKING_ID, 9);
      udev_touch_event(pad, EV_ABS, ABS_MT_SLOT, 1);
      udev_touch_event(pad, EV_ABS, ABS_MT_TRACKING_ID, -1);
      udev_touch_event(pad, EV_KEY, BTN_LEFT, 0);
      if (view->touch_down != 1)
         bad++;
      if (bad != before)
         printf("FAIL udev_checked_test: the touchpad's events did not reach the view as sent\n");
   }

   if (bad)
   {
      printf("FAIL udev_checked_test: %u disagreements\n", bad);
      return 1;
   }
   printf("PASS udev_checked_test: 4000 random pads; what the bridge would"
         " read, copied or lent, is what the driver says; a touchpad node's"
         " slots and click reach the pad's view\n");
   return 0;
}
