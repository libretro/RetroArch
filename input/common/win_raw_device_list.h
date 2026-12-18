/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef WIN_RAW_DEVICE_LIST_H
#define WIN_RAW_DEVICE_LIST_H

#include <stdlib.h>
#include <windows.h>
#include <retro_inline.h>

/* Borrow the caller's buffer for the common case. The caller frees
 * a non-NULL result only when it differs from that buffer. */
static INLINE RAWINPUTDEVICELIST *win_raw_device_list_read(
      RAWINPUTDEVICELIST *scratch, UINT slots, UINT *count)
{
   RAWINPUTDEVICELIST *devices = scratch;
   UINT capacity = slots;
   UINT n = GetRawInputDeviceList(devices, &capacity, sizeof(*devices));

   /* On insufficient space Windows reports the required capacity.
    * Only the return value counts devices present at the actual read. */
   if (n == (UINT)-1)
   {
      if (capacity <= slots || capacity > (size_t)-1 / sizeof(*devices))
         return NULL;
      if (!(devices = (RAWINPUTDEVICELIST*)malloc(capacity * sizeof(*devices))))
         return NULL;
      n = GetRawInputDeviceList(devices, &capacity, sizeof(*devices));
      if (n == (UINT)-1)
      {
         free(devices);
         return NULL;
      }
   }
   *count = n;
   return devices;
}

#endif
