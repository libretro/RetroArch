/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2026 - The RetroArch team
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

#ifndef VULKAN_SURFACE_FORMAT_H__
#define VULKAN_SURFACE_FORMAT_H__

/* Which 8-bit SDR surface format, or which HDR mode, the swapchain is
 * created with.
 *
 * B8G8R8A8_UNORM (DRM XRGB8888/ARGB8888) is the one format every display
 * plane scans out, so a compositor can put a fullscreen window straight
 * on the primary plane only when the swapchain uses it; drivers that list
 * an RGBA-ordered format first (DRM XBGR8888) otherwise leave the window
 * composited.  It is also the layout of the driver's own offscreen and
 * readback buffers.  It is taken in the sRGB colour space whenever the
 * surface lists it, and the first 8-bit UNORM format otherwise. */

#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

#include "../include/vulkan/vulkan_core.h"
#include "../video_hdr_metadata.h"

/* Index into formats[] of the format to use, or -1 when the surface lists
 * no 8-bit UNORM format. */
static INLINE int vulkan_sdr8_surface_format(
      const VkSurfaceFormatKHR *formats, uint32_t count)
{
   uint32_t i;
   int first = -1;

   for (i = 0; i < count; i++)
   {
      VkFormat f = formats[i].format;
      if (     f == VK_FORMAT_B8G8R8A8_UNORM
            && formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
         return (int)i;
      if (     first < 0
            && (   f == VK_FORMAT_B8G8R8A8_UNORM
                || f == VK_FORMAT_R8G8B8A8_UNORM
                || f == VK_FORMAT_A8B8G8R8_UNORM_PACK32))
         first = (int)i;
   }

   return first;
}

/* The HDR mode to make the swapchain in (1 HDR10, 2 scRGB, 0 SDR): the
 * mode asked if the surface lists its format and colour space, else the
 * other HDR mode if listed, else SDR. */
static INLINE unsigned vulkan_hdr_surface_mode(unsigned asked,
      int hdr10, int scrgb)
{
   if (asked == 1)
      return hdr10 ? 1 : (scrgb ? 2 : 0);
   if (asked == 2)
      return scrgb ? 2 : (hdr10 ? 1 : 0);
   return 0;
}

/* The HDR modes asked (bit n for mode n) that make the swapchain made in
 * mode @made again on a surface that lists HDR10 (@hdr10) and scRGB
 * (@scrgb) as it does */
static INLINE unsigned vulkan_hdr_surface_serves(unsigned made,
      int hdr10, int scrgb)
{
   unsigned asked;
   unsigned serves = 0;
   for (asked = 0; asked < 3; asked++)
      if (vulkan_hdr_surface_mode(asked, hdr10, scrgb) == made)
         serves |= 1u << asked;
   return serves;
}

/* The video_hdr_outcome_table() word of the swapchain made in mode @made
 * for @asked on a surface that lists HDR10 (@hdr10) and scRGB (@scrgb)
 * as it does; @supported false where the context has no HDR colour
 * spaces, @sdr_known false where the WSI cannot tell an SDR display
 * from a missing HDR path */
static INLINE unsigned vulkan_hdr_surface_outcome(bool supported,
      int hdr10, int scrgb, unsigned made, unsigned asked, bool sdr_known)
{
   unsigned why = VIDEO_HDR_REASON_NONE;
   if (!supported)
      why = VIDEO_HDR_REASON_NOT_SUPPORTED;
   else if (!hdr10 && !scrgb)
      why = sdr_known ? VIDEO_HDR_REASON_DISPLAY_SDR
            : VIDEO_HDR_REASON_NOT_SUPPORTED;
   return video_hdr_outcome_table(made, asked,
         supported ? vulkan_hdr_surface_mode(1, hdr10, scrgb) : 0,
         supported ? vulkan_hdr_surface_mode(2, hdr10, scrgb) : 0,
         why);
}

#endif
