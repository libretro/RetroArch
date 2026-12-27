/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (start_code.h).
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

#ifndef __LIBRETRO_SDK_FORMAT_START_CODE_H__
#define __LIBRETRO_SDK_FORMAT_START_CODE_H__

#include <stddef.h>
#include <stdint.h>

#include <retro_inline.h>

/* The offset of the next 00 00 01, whole, at or after @from: what the
 * units of MPEG-1 to MPEG-4 video, H.264 and H.265 begin with. @len when
 * there is none.
 *
 * It looks at the third byte, which nearly always rules out three
 * places at once. */
static INLINE size_t start_code_find(const uint8_t *data, size_t from,
      size_t len)
{
   while (from < len && len - from > 2)
   {
      const uint8_t *p = data + from;
      if (p[2] > 1)
         from += 3;
      else if (!p[2])
         from++;
      else if (!p[0] && !p[1])
         return from;
      else
         from += 3;
   }
   return len;
}

#endif
