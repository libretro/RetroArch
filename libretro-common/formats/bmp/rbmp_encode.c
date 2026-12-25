/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rbmp_encode.c).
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

/*
 * What it implements: uncompressed BMP encoding from pixel data.
 *
 * What it does not implement: BMP decoding, RLE encoding or embedded
 * JPEG/PNG encoding.
 */

#include <stdlib.h>
#include <string.h>

#include <formats/rbmp.h>
#include <retro_endianness.h>
#include <gfx/scaler/pixconv.h>

/* This TU is a pure encoder: bytes in -> bytes out.  It has no stream
 * or VFS dependency of any kind - the only includes are the C library
 * and its own header - so it can be vendored as a single file.  The
 * primary entry point is rbmp_save_image_string() (exact-size heap
 * buffer); rbmp_row_size() and rbmp_encode_row() expose the row
 * primitives for callers that stream rows to a sink of their own.
 * The intfstream writer rbmp_save_image_stream() and the legacy
 * path-based rbmp_save_image() both live in file/rbmp_file.c, built
 * on those primitives. */

void form_bmp_header(uint8_t *header,
      unsigned width, unsigned height,
      bool is32bpp)
{
   unsigned line_size  = (width * (is32bpp?4:3) + 3) & ~3;
   unsigned size       = line_size * height + 54;
   unsigned size_array = line_size * height;

   memset(header, 0, 54);
   header[0]  = 'B';
   header[1]  = 'M';
   retro_set_unaligned_32le(header + 2, size);
   header[10] = 54; /* pixel offset */
   header[14] = 40; /* DIB header size */
   retro_set_unaligned_32le(header + 18, width);
   retro_set_unaligned_32le(header + 22, height);
   header[26] = 1; /* planes */
   header[28] = is32bpp ? 32 : 24;
   retro_set_unaligned_32le(header + 34, size_array);
   retro_set_unaligned_32le(header + 38, 2835); /* pixels per metre */
   retro_set_unaligned_32le(header + 42, 2835);
}

size_t rbmp_row_size(unsigned width, enum rbmp_source_type type)
{
   unsigned bpp = (type == RBMP_SOURCE_TYPE_ARGB8888) ? 4 : 3;
   return ((size_t)width * bpp + 3) & ~(size_t)3;
}

/* Write four BGR triples as three words. The BMP header leaves the
 * first row two bytes off a word boundary. */
static INLINE void rbmp_pack_four(uint8_t *dst, uint32_t a, uint32_t b,
      uint32_t c, uint32_t d)
{
   retro_set_unaligned_32le(dst,      (a & 0xffffff) | (b << 24));
   retro_set_unaligned_32le(dst + 4, ((b >> 8) & 0xffff) | (c << 16));
   retro_set_unaligned_32le(dst + 8, ((c >> 16) & 0xff) | (d << 8));
}

static void rbmp_convert_row(uint8_t *dst, const uint8_t *src, unsigned width,
      bool rgb565)
{
   while (width >= 4)
   {
      if (rgb565)
      {
         uint16_t p[4];
         memcpy(p, src, sizeof(p));
         rbmp_pack_four(dst, pixconv_rgb565_to_xrgb8888(p[0]),
               pixconv_rgb565_to_xrgb8888(p[1]),
               pixconv_rgb565_to_xrgb8888(p[2]),
               pixconv_rgb565_to_xrgb8888(p[3]));
         src += sizeof(p);
      }
      else
      {
         uint32_t p[4];
         memcpy(p, src, sizeof(p));
         rbmp_pack_four(dst, p[0], p[1], p[2], p[3]);
         src += sizeof(p);
      }
      dst += 12;
      width -= 4;
   }
   while (width--)
   {
      uint32_t pixel;
      if (rgb565)
      {
         uint16_t p;
         memcpy(&p, src, sizeof(p));
         pixel = pixconv_rgb565_to_xrgb8888(p);
         src += sizeof(p);
      }
      else
      {
         memcpy(&pixel, src, sizeof(pixel));
         src += sizeof(pixel);
      }
      pixel = retro_cpu_to_le32(pixel);
      memcpy(dst, &pixel, 3);
      dst += 3;
   }
}

bool rbmp_can_borrow_row(unsigned width, unsigned pitch,
      enum rbmp_source_type type)
{
   if (!width)
      return false;
#ifndef MSB_FIRST
   if (type == RBMP_SOURCE_TYPE_ARGB8888)
      return true;
#endif
   if (type != RBMP_SOURCE_TYPE_BGR24)
      return false;
   /* Keep existing padding only for an exact positive stride. Otherwise
    * borrow only a complete payload requiring no BMP padding. */
   return ((int)pitch >= 0 && pitch == rbmp_row_size(width, type))
         || (!(width & 3) && ((int)pitch < 0 ? 0u - pitch : pitch)
               >= (size_t)width * 3);
}

/* Produce one padded output row.  Returns either @line (row was
 * converted/padded into the scratch buffer) or @src directly when the
 * source row can be emitted as-is, letting callers skip a copy. */
static const uint8_t *rbmp_fill_row(uint8_t *line, const uint8_t *src,
      unsigned width, size_t line_size, unsigned pitch,
      enum rbmp_source_type type)
{
   size_t copy;

   switch (type)
   {
      case RBMP_SOURCE_TYPE_ARGB8888:
         /* A 32bpp row is naturally 4-byte aligned, so no padding
          * exists, and on a little-endian host its words are the
          * file's bytes. */
#ifdef MSB_FIRST
         for (copy = 0; copy < width; copy++)
         {
            uint32_t v;
            memcpy(&v, src + copy * 4, sizeof(v));
            retro_set_unaligned_32le(line + copy * 4, v);
         }
         return line;
#else
         return src;
#endif
      case RBMP_SOURCE_TYPE_BGR24:
         if (rbmp_can_borrow_row(width, pitch, type))
            return src;
         copy = (size_t)width * 3;
         if ((int)pitch >= 0 && (size_t)pitch < copy)
            copy = (size_t)pitch;
         memcpy(line, src, copy);
         memset(line + copy, 0, line_size - copy);
         return line;
      case RBMP_SOURCE_TYPE_XRGB888:
      case RBMP_SOURCE_TYPE_RGB565:
         rbmp_convert_row(line, src, width, type == RBMP_SOURCE_TYPE_RGB565);
         break;
      default:
         /* Unknown source type: emit a zeroed (black) row so the file
          * still matches the size declared in its header.  (The old
          * path-based writer emitted a header-only, truncated file
          * here.) */
         memset(line, 0, line_size);
         return line;
   }

   /* Deterministic 0-3 bytes of row padding for the converted formats. */
   memset(line + (size_t)width * 3, 0, line_size - (size_t)width * 3);
   return line;
}

const uint8_t *rbmp_encode_row(uint8_t *line, const void *row,
      unsigned width, unsigned pitch, enum rbmp_source_type type)
{
   if (!line || !row || !width)
      return NULL;
   return rbmp_fill_row(line, (const uint8_t*)row, width,
         rbmp_row_size(width, type), pitch, type);
}

uint8_t *rbmp_save_image_string(
      const void *frame,
      unsigned width, unsigned height, unsigned pitch,
      enum rbmp_source_type type,
      size_t *out_len)
{
   unsigned j;
   size_t line_size;
   size_t _len;
   uint8_t *buf       = NULL;
   uint8_t *dst       = NULL;
   const uint8_t *src = (const uint8_t*)frame;
   /* pitch travels through the public API as unsigned (historical),
    * but callers pass negative strides to walk bottom-up sources
    * top-down; reinterpret it as signed for the row walk, exactly as
    * the old RFILE-based writer did. */
   int s_pitch        = (int)pitch;

   if (!frame || !out_len || !width || !height)
      return NULL;

   line_size = rbmp_row_size(width, type);

   /* BMP output size is exact and fixed:
    * 54-byte header + line_size * height rows. */
   if (line_size > ((size_t)-1 - 54) / height)
      return NULL;
   _len      = 54 + line_size * height;

   if (!(buf = (uint8_t*)malloc(_len)))
      return NULL;

   form_bmp_header(buf, width, height, type == RBMP_SOURCE_TYPE_ARGB8888);

   dst = buf + 54;
   if (s_pitch > 0 && (size_t)s_pitch == line_size
         && rbmp_can_borrow_row(width, pitch, type))
      memcpy(dst, src, _len - 54);
   else
   {
      for (j = 0; j < height; j++, dst += line_size)
      {
         const uint8_t *row = rbmp_fill_row(dst, src, width,
               line_size, pitch, type);
         if (row != dst)
            memcpy(dst, row, line_size);
         if (j + 1 < height)
            src += s_pitch;
      }
   }

   *out_len = _len;
   return buf;
}
