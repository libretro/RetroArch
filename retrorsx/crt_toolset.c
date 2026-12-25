/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <ppu-lv2.h>
#include <sysutil/video.h>
#include <file/file_path.h>
#include "crt_toolset.h"

int retrorsx_crt_requested;

static int is_hen(void)
{
   lv2syscall1(8, 0x1337);
   return_to_user_prog(int);
}

static int firmware(void)
{
   /* PS3MAPI GET_FW_VERSION */
   lv2syscall2(8, 0x7777, 0x0014);
   return_to_user_prog(int);
}

const char *retrorsx_crt_check(void)
{
   videoState state;
   videoDeviceInfo device;
   if (videoGetState(0, 0, &state) || videoGetDeviceInfo(0, 0, &device)
         || (state.displayMode.resolution != VIDEO_RESOLUTION_480
          && state.displayMode.resolution != VIDEO_RESOLUTION_576)
         || (device.portType != VIDEO_PORT_COMPOSITE
          && device.portType != VIDEO_PORT_COMPONENT
          && device.portType != VIDEO_PORT_RGB
          && device.portType != VIDEO_PORT_SCART
          && device.portType != VIDEO_PORT_D))
      return "Set AV Multi Out to 480i or 576i first.";
   if (is_hen() == 0x1337 || firmware() != 0x0493)
      return "CRT Toolset requires 4.93 CFW with Cobra and PS3MAPI.";
   if (!path_is_valid(CRT_TOOLSET_SELF))
      return "CRT Toolset is missing. Reinstall the CRT build.";
   return NULL;
}
