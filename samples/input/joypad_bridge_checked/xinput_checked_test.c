/* The XInput-only joypad driver (UWP, Xbox, builds without
 * DirectInput), held to what the snapshot bridge assumes of a driver
 * it serves (see bridge_view.h). The driver source is included for its
 * state table: each pad's XINPUT_GAMEPAD is filled here by hand and made
 * its view as the poll makes it, and the view held to what XInput's
 * state says. XInput itself is not called, so it runs under Wine with
 * no controller. */
#include "../../../input/drivers_joypad/xinput_joypad.c"

#include "bridge_view.h"

int main(void)
{
   static const uint16_t expected_buttons[] = {
      XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
      XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER,
      XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_LEFT_THUMB,
      XINPUT_GAMEPAD_RIGHT_THUMB, XINPUT_GAMEPAD_GUIDE
   };
   unsigned n, i, bad = 0;


   for (n = 0; n < 4000; n++)
   {
      unsigned port            = n % 4;
      XINPUT_GAMEPAD test_gamepad;
      XINPUT_GAMEPAD *pad      = &test_gamepad;
      unsigned r               = bv_rand() % 8;

      g_xinput_states[port].connected = true;
      pad->wButtons            = (WORD)bv_rand();
      pad->bLeftTrigger        = (BYTE)bv_rand();
      pad->bRightTrigger       = (BYTE)bv_rand();
      pad->sThumbLX            = (r == 0) ? 0 : (r == 1) ? 32767
                               : (r == 2) ? (SHORT)-32768 : (SHORT)bv_rand();
      pad->sThumbLY            = (SHORT)bv_rand();
      pad->sThumbRX            = (SHORT)bv_rand();
      pad->sThumbRY            = (SHORT)bv_rand();
      /* as the poll makes it */
      g_xinput_guide_button_supported = (n & 4) != 0;
      xinput_joypad_make_view(&g_xinput_states[port].view, pad);
      for (i = 0; i < ARRAY_SIZE(expected_buttons); i++)
         if (     (xinput_joypad.button(port, (uint16_t)i) != 0)
               != ((pad->wButtons & expected_buttons[i]) != 0
                     && (i != 10 || g_xinput_guide_button_supported)))
            bad++;
      if (     (xinput_joypad.button(port, HAT_MAP(0, HAT_DOWN_MASK)) != 0)
            != ((pad->wButtons & XINPUT_GAMEPAD_DPAD_DOWN) != 0))
         bad++;
      if (xinput_joypad.axis(port, AXIS_POS(4)) != pad->bLeftTrigger * 32767 / 255)
         bad++;
      if (     xinput_joypad.axis(port, AXIS_NEG(0))
            != ((pad->sThumbLX == -32768) ? -32767
               : (pad->sThumbLX < 0) ? pad->sThumbLX : 0))
         bad++;
      bad += bv_compare(&xinput_joypad, port);
      bad += bv_compare_view(&xinput_joypad, port);
   }

   /* a port with no controller: no buttons, no axes, and nothing read
    * from before the table (the port's index used to be -1 there) */
   {
      input_bits_t bits;
      g_xinput_states[2].connected = false;
      xinput_joypad_get_buttons(2, &bits);
      for (i = 0; i < 256; i++)
         if (BIT256_GET(bits, i))
            bad++;
      if (xinput_joypad_button(2, 0) || xinput_joypad_axis(2, AXIS_POS(0)))
         bad++;
      if (xinput_joypad_button(9, 0) || xinput_joypad_axis(9, AXIS_POS(0)))
         bad++;
   }

   if (bad)
   {
      printf("FAIL xinput_checked_test: %u disagreements\n", bad);
      return 1;
   }
   printf("PASS xinput_checked_test: 4000 random pads; what the bridge would"
         " read is what the driver says\n");
   return 0;
}
