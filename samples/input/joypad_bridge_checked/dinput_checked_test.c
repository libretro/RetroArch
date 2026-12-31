/* The DirectInput joypad driver, held to what the snapshot bridge
 * assumes of a driver it serves (see bridge_view.h). The driver source
 * is included for its pad table: each pad's DIJOYSTATE2 is filled here
 * by hand and made the pad's view as the poll makes it, and the view is
 * held to what DirectInput's state says - a button down, a hat's
 * eight ways, an axis's value. No device is opened, so it runs under
 * Wine with none. */
#include "../../../input/drivers_joypad/dinput_joypad.c"

#include "dinput_enum_check.h"

#include "bridge_view.h"

/* What a hat at @pov holds of direction @dir, as DirectInput puts it:
 * the four ways and the four between them, nothing else */
static int pov_holds(DWORD pov, uint16_t dir)
{
   switch (dir)
   {
      case HAT_UP_MASK:    return pov == 0     || pov == 4500  || pov == 31500;
      case HAT_RIGHT_MASK: return pov == 9000  || pov == 4500  || pov == 13500;
      case HAT_DOWN_MASK:  return pov == 18000 || pov == 13500 || pov == 22500;
      case HAT_LEFT_MASK:  return pov == 27000 || pov == 22500 || pov == 31500;
   }
   return 0;
}

static void pad_handoff_done(struct dinput_enum_job *job)
{
}

/* The callback's strings expire before the job hands the pad over. */
static unsigned check_pad_handoff(void)
{
   struct dinput_enum_job *job;
   struct dinput_joypad_data *pad = &g_pads[0];
   DIDEVICEINSTANCE inst;
   unsigned bad;

   if (!(job = (struct dinput_enum_job*)calloc(1, sizeof(*job))))
      return 1;

   memset(&inst, 0, sizeof(inst));
#ifdef UNICODE
   memcpy(inst.tszProductName, L"Pad\x00e9", sizeof(L"Pad\x00e9"));
#else
   memcpy(inst.tszProductName, "Pad\xc3\xa9", sizeof("Pad\xc3\xa9"));
#endif
   memcpy(inst.tszInstanceName, TEXT("player"), sizeof(TEXT("player")));
   dinput_pad_copy_names(&job->pads[0], &inst);
   memset(&inst, 0, sizeof(inst));
   dinput_pad_rebind_rumble(&job->pads[0]);
   job->pads[0].xinput_layout = true;
   job->cnt         = 1;
   job->done        = pad_handoff_done;
   job->pads[1].vid = 123; /* mark the unused tail */
   retro_atomic_store_release_int(&job->refs, 2);
   retro_atomic_store_release_int(&job->walk_done, 1);
   g_dinput_enum_job = job;
   dinput_enum_job_poll();

   /* The walk drops its last reference after the main thread. */
   bad = job->cnt || g_joypad_cnt != 1 || job->pads[1].vid != 123
      || g_pads[1].vid || g_pads[1].rumble_props.rgdwAxes;
   dinput_enum_job_unref(job);
   bad += pad->rumble_props.rgdwAxes != &pad->rumble_axis
      || !pad->joy_name || strcmp(pad->joy_name, "Pad\xc3\xa9")
      || pad->joy_friendly_name != pad->joy_name + sizeof("Pad\xc3\xa9")
      || strcmp(pad->joy_friendly_name, "player");
   pad->joypad = (LPDIRECTINPUTDEVICE8)&inst;
   bad += !dinput_joypad_is_xpad(0) || dinput_joypad_is_xpad(1);
   pad->joypad = NULL;
   bad += dinput_joypad_is_xpad(0);
   dinput_pad_release(pad);
   g_joypad_cnt = 0;
   return bad || pad->joy_name || pad->joy_friendly_name;
}

/* If the driver goes away first, the walk releases its accepted pads. */
static unsigned check_abandoned_walk(void)
{
   struct dinput_enum_job *job;
   unsigned before = ignored_releases;
   unsigned i;

   if (!(job = (struct dinput_enum_job*)calloc(1, sizeof(*job))))
      return 1;
   retro_atomic_store_release_int(&job->refs, 2);
   for (i = 0; i < 2; i++)
      create_ignored_pad(NULL, NULL, &job->pads[i].joypad, NULL);
   job->cnt = 2;
   g_dinput_enum_job = job;
   dinput_enum_job_abandon();
   dinput_enum_job_unref(job);
   return ignored_releases != before + 2;
}

int main(void)
{
   static const DWORD povs[] = {
      0xFFFFFFFF, 0, 4500, 9000, 13500, 18000, 22500, 27000, 31500,
      100, 36000 };
   unsigned n, i, bad = 0;

   {
      DIDEVCAPS caps = {0};
      caps.dwButtons = 10;
      caps.dwAxes = 5;
      caps.dwPOVs = 1;
      bad += !dinput_xinput_layout("HID#VID_045E&PID_02EA&IG_00", &caps);
      bad += dinput_xinput_layout("HID#VID_045E&PID_02EA", &caps);
      caps.dwAxes++;
      bad += dinput_xinput_layout("HID#VID_045E&PID_02EA&IG_00", &caps);
   }
   bad += check_pad_handoff();
   bad += check_ignored_pad(enum_joypad_cb);
   bad += check_abandoned_walk();
   for (n = 0; n < 4000; n++)
   {
      struct dinput_joypad_data *pad = &g_pads[n % 3];
      DIJOYSTATE2 report;
      LONG *axes[8];

      pad->joypad = (LPDIRECTINPUTDEVICE8)(uintptr_t)1; /* never called through */
      for (i = 0; i < sizeof(report.rgbButtons); i++)
         report.rgbButtons[i] = (bv_rand() & 1) ? 0x80 : 0;
      for (i = 0; i < 4; i++)
         report.rgdwPOV[i] = povs[bv_rand() % (sizeof(povs) / sizeof(povs[0]))];
      axes[0] = &report.lX;   axes[1] = &report.lY;
      axes[2] = &report.lZ;   axes[3] = &report.lRx;
      axes[4] = &report.lRy;  axes[5] = &report.lRz;
      axes[6] = &report.rglSlider[0];
      axes[7] = &report.rglSlider[1];
      for (i = 0; i < 8; i++)
      {
         unsigned r = bv_rand() % 8;
         *axes[i]   = (r == 0) ? 0
                    : (r == 1) ? 0x7fff
                    : (r == 2) ? -0x7fff
                    : (r == 3) ? -0x8000
                    : (LONG)(int16_t)bv_rand();
      }
      /* as the poll makes it */
      dinput_pad_make_view(&pad->view, &report);
      for (i = 0; i < ARRAY_SIZE_RGB_BUTTONS; i++)
         if (     (dinput_joypad.button(n % 3, (uint16_t)i) != 0)
               != (report.rgbButtons[i] != 0))
            bad++;
      for (i = 0; i < 4; i++)
      {
         static const uint16_t dirs[4] = {
            HAT_UP_MASK, HAT_DOWN_MASK, HAT_LEFT_MASK, HAT_RIGHT_MASK };
         unsigned d;
         for (d = 0; d < 4; d++)
            if (     (dinput_joypad.button(n % 3, (uint16_t)HAT_MAP(i, dirs[d])) != 0)
                  != pov_holds(report.rgdwPOV[i], dirs[d]))
               bad++;
      }
      for (i = 0; i < 8; i++)
         if ((int16_t)(dinput_joypad.axis(n % 3, AXIS_POS(i))
                  + dinput_joypad.axis(n % 3, AXIS_NEG(i))) != (int16_t)*axes[i])
            bad++;
      bad += bv_compare(&dinput_joypad, n % 3);
      bad += bv_compare_view(&dinput_joypad, n % 3);
   }

   /* a port with no pad on it has no buttons, and no view */
   {
      input_bits_t bits;
      g_pads[5].joypad = NULL;
      BIT256_SET(g_pads[5].view.buttons, 3);
      if (dinput_joypad.view(5))
         bad++;
      dinput_joypad_get_buttons(5, &bits);
      for (i = 0; i < 256; i++)
         if (BIT256_GET(bits, i))
            bad++;
   }

   /* a pad that does not read holds nothing, its hats centred */
   g_pads[0].view.hats = 0xFFFF;
   dinput_pad_release_state(&g_pads[0]);
   for (i = 0; i < 4; i++)
      if (dinput_joypad.button(0, (uint16_t)HAT_MAP(i, HAT_UP_MASK)))
         bad++;

   if (bad)
   {
      printf("FAIL dinput_checked_test: %u disagreements\n", bad);
      return 1;
   }
   printf("PASS dinput_checked_test: 4000 random pads; what the bridge would"
         " read is what the driver says\n");
   return 0;
}
