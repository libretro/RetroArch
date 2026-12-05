/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vulkan_surface_format_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* vulkan_sdr8_surface_format() against the surface format lists drivers
 * report.  A list that puts an RGBA-ordered format ahead of B8G8R8A8
 * must still yield B8G8R8A8, since only that format reaches a display
 * plane through the compositor; a list without it keeps the first 8-bit
 * UNORM entry, and a list with none yields -1. */

#include <stdio.h>

#include "../../../gfx/common/vulkan_surface_format.h"

#define SRGB VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
#define EXT  VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT

static int failures = 0;

static void expect(const char *name,
      const VkSurfaceFormatKHR *formats, uint32_t count, int want)
{
   int got = vulkan_sdr8_surface_format(formats, count);
   if (got != want)
   {
      printf("[FAIL] %s: index %d, expected %d\n", name, got, want);
      failures++;
   }
   else
      printf("[ok]   %s\n", name);
}

static void expect_hdr(const char *name,
      unsigned asked, int hdr10, int scrgb, unsigned want)
{
   unsigned got = vulkan_hdr_surface_mode(asked, hdr10, scrgb);
   if (got != want)
   {
      printf("[FAIL] %s: mode %u, expected %u\n", name, got, want);
      failures++;
   }
   else
      printf("[ok]   %s\n", name);
}

static void expect_serves(const char *name,
      unsigned made, int hdr10, int scrgb, unsigned want)
{
   unsigned got = vulkan_hdr_surface_serves(made, hdr10, scrgb);
   if (got != want)
   {
      printf("[FAIL] %s: asks 0x%x, expected 0x%x\n", name, got, want);
      failures++;
   }
   else
      printf("[ok]   %s\n", name);
}

static void expect_outcome(const char *name, unsigned w, unsigned ask,
      unsigned mode, unsigned reason)
{
   unsigned got_mode   = VIDEO_HDR_OUTCOME_MODE(w, ask);
   unsigned got_reason = VIDEO_HDR_OUTCOME_REASON(w, ask);
   if (got_mode != mode || got_reason != reason)
   {
      printf("[FAIL] %s: ask %u makes %u for reason %u, expected %u for %u\n",
            name, ask, got_mode, got_reason, mode, reason);
      failures++;
   }
   else
      printf("[ok]   %s\n", name);
}

/* The outcome word, each ask against the pairs the surface lists */
static void test_surface_outcome(void)
{
   unsigned w = vulkan_hdr_surface_outcome(true, 0, 1, 2, 1, true);
   expect_outcome("scrgb only, hdr10 asked", w, 1, 2,
         VIDEO_HDR_REASON_NOT_AVAILABLE);
   expect_outcome("scrgb only, scrgb asked", w, 2, 2,
         VIDEO_HDR_REASON_NONE);
   expect_outcome("scrgb only, off asked",   w, 0, 0,
         VIDEO_HDR_REASON_NONE);
   if (     VIDEO_HDR_OUTCOME_MADE(w)  != 2
         || VIDEO_HDR_OUTCOME_ASKED(w) != 1)
   {
      printf("[FAIL] scrgb only: made %u asked %u, expected 2 and 1\n",
            VIDEO_HDR_OUTCOME_MADE(w), VIDEO_HDR_OUTCOME_ASKED(w));
      failures++;
   }

   w = vulkan_hdr_surface_outcome(true, 1, 0, 1, 2, true);
   expect_outcome("hdr10 only, scrgb asked", w, 2, 1,
         VIDEO_HDR_REASON_NOT_AVAILABLE);
   expect_outcome("hdr10 only, hdr10 asked", w, 1, 1,
         VIDEO_HDR_REASON_NONE);

   w = vulkan_hdr_surface_outcome(true, 0, 0, 0, 1, true);
   expect_outcome("no hdr pair, hdr10 asked", w, 1, 0,
         VIDEO_HDR_REASON_DISPLAY_SDR);
   expect_outcome("no hdr pair, scrgb asked", w, 2, 0,
         VIDEO_HDR_REASON_DISPLAY_SDR);

   /* A WSI that cannot tell an SDR display (X11) */
   w = vulkan_hdr_surface_outcome(true, 0, 0, 0, 1, false);
   expect_outcome("no hdr pair, sdr unknown, hdr10 asked", w, 1, 0,
         VIDEO_HDR_REASON_NOT_SUPPORTED);
   expect_outcome("no hdr pair, sdr unknown, scrgb asked", w, 2, 0,
         VIDEO_HDR_REASON_NOT_SUPPORTED);
   expect_outcome("no hdr pair, sdr unknown, off asked",   w, 0, 0,
         VIDEO_HDR_REASON_NONE);
   w = vulkan_hdr_surface_outcome(true, 0, 1, 2, 1, false);
   expect_outcome("scrgb only, sdr unknown, hdr10 asked", w, 1, 2,
         VIDEO_HDR_REASON_NOT_AVAILABLE);

   w = vulkan_hdr_surface_outcome(false, 1, 1, 0, 2, true);
   expect_outcome("no colour space, scrgb asked", w, 2, 0,
         VIDEO_HDR_REASON_NOT_SUPPORTED);
   expect_outcome("no colour space, hdr10 asked", w, 1, 0,
         VIDEO_HDR_REASON_NOT_SUPPORTED);

   w = vulkan_hdr_surface_outcome(true, 1, 1, 1, 1, true);
   expect_outcome("both, hdr10 asked", w, 1, 1, VIDEO_HDR_REASON_NONE);
   expect_outcome("both, scrgb asked", w, 2, 2, VIDEO_HDR_REASON_NONE);
}

int main(void)
{
   /* RGBA listed first, as the NVIDIA Wayland WSI does. */
   static const VkSurfaceFormatKHR rgba_first[] = {
      { VK_FORMAT_R8G8B8A8_UNORM,           SRGB },
      { VK_FORMAT_R8G8B8A8_SRGB,            SRGB },
      { VK_FORMAT_B8G8R8A8_UNORM,           SRGB },
      { VK_FORMAT_B8G8R8A8_SRGB,            SRGB }
   };
   /* BGRA listed first, as Mesa does. */
   static const VkSurfaceFormatKHR bgra_first[] = {
      { VK_FORMAT_B8G8R8A8_SRGB,            SRGB },
      { VK_FORMAT_B8G8R8A8_UNORM,           SRGB },
      { VK_FORMAT_R8G8B8A8_UNORM,           SRGB }
   };
   /* 10-bit and an extended-colour-space BGRA ahead of the sRGB one. */
   static const VkSurfaceFormatKHR wide_first[] = {
      { VK_FORMAT_A2B10G10R10_UNORM_PACK32, SRGB },
      { VK_FORMAT_B8G8R8A8_UNORM,           EXT  },
      { VK_FORMAT_A8B8G8R8_UNORM_PACK32,    SRGB },
      { VK_FORMAT_B8G8R8A8_UNORM,           SRGB }
   };
   /* No BGRA at all: the first 8-bit UNORM entry. */
   static const VkSurfaceFormatKHR no_bgra[] = {
      { VK_FORMAT_R8G8B8A8_SRGB,            SRGB },
      { VK_FORMAT_A8B8G8R8_UNORM_PACK32,    SRGB },
      { VK_FORMAT_R8G8B8A8_UNORM,           SRGB }
   };
   /* BGRA only in a non-sRGB colour space still beats nothing. */
   static const VkSurfaceFormatKHR bgra_ext_only[] = {
      { VK_FORMAT_R16G16B16A16_SFLOAT,      EXT  },
      { VK_FORMAT_B8G8R8A8_UNORM,           EXT  }
   };
   static const VkSurfaceFormatKHR none[] = {
      { VK_FORMAT_R16G16B16A16_SFLOAT,      EXT  },
      { VK_FORMAT_R5G6B5_UNORM_PACK16,      SRGB }
   };

   expect("rgba listed first",     rgba_first,    4, 2);
   expect("bgra listed first",     bgra_first,    3, 1);
   expect("wide formats first",    wide_first,    4, 3);
   expect("no bgra",               no_bgra,       3, 1);
   expect("bgra extended only",    bgra_ext_only, 2, 1);
   expect("no 8-bit unorm",        none,          2, -1);
   expect("empty list",            none,          0, -1);

   expect_hdr("off stays off",           0, 1, 1, 0);
   expect_hdr("hdr10 asked, both",       1, 1, 1, 1);
   expect_hdr("hdr10 asked, scrgb only", 1, 0, 1, 2);
   expect_hdr("hdr10 asked, hdr10 only", 1, 1, 0, 1);
   expect_hdr("hdr10 asked, neither",    1, 0, 0, 0);
   expect_hdr("scrgb asked, both",       2, 1, 1, 2);
   expect_hdr("scrgb asked, hdr10 only", 2, 1, 0, 1);
   expect_hdr("scrgb asked, scrgb only", 2, 0, 1, 2);
   expect_hdr("scrgb asked, neither",    2, 0, 0, 0);
   expect_hdr("out of range",            3, 1, 1, 0);

   /* The asks that make the swapchain made again, bit n for mode n */
   expect_serves("scrgb only, scrgb made",  2, 0, 1, 0x6);
   expect_serves("scrgb only, sdr made",    0, 0, 1, 0x1);
   expect_serves("hdr10 only, hdr10 made",  1, 1, 0, 0x6);
   expect_serves("both, hdr10 made",        1, 1, 1, 0x2);
   expect_serves("both, scrgb made",        2, 1, 1, 0x4);
   expect_serves("both, sdr made",          0, 1, 1, 0x1);
   expect_serves("neither, sdr made",       0, 0, 0, 0x7);
   expect_serves("neither, hdr10 made",     1, 0, 0, 0x0);

   test_surface_outcome();

   if (failures)
   {
      printf("%d failure(s)\n", failures);
      return 1;
   }
   printf("all passed\n");
   return 0;
}
