/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2015 - Jay McCarthy
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

#include <CoreFoundation/CFString.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

/* Before TARGET_OS_IPHONE is read: it is defined here, and only an SDK
 * header that happens to include this first made it so */
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#if TARGET_OS_IPHONE
#include <CoreText/CoreText.h>
#include <CoreGraphics/CoreGraphics.h>
#else
#include <ApplicationServices/ApplicationServices.h>
#endif

#include "../font_driver.h"
#include <retro_miscellaneous.h>
#include "stroke_font.h"

/* Empty pixels kept around each glyph. CoreText's glyph bounds are
 * the exact outline, but antialiasing also covers pixels just outside
 * it; without this margin those are cut off and the glyph's curves
 * come out flat. The cell is 2 * CT_GLYPH_PADDING larger than the
 * font size to hold it. */
#define CT_GLYPH_PADDING 2

/* CTFontDrawGlyphs (macOS 10.7, iOS 3.2) draws a glyph by its index:
 * no string, attributed string or line is made for it, and the fill
 * color is the context's. Older macOS draws through a CTLine. */
#if TARGET_OS_IPHONE || (defined(MAC_OS_X_VERSION_MIN_REQUIRED) \
      && MAC_OS_X_VERSION_MIN_REQUIRED >= 1070)
#define CT_DRAW_GLYPHS
#endif

typedef struct coretext_face
{
   CTFontRef font_face;
   stroke_canvas *strokes; /* Only for the built-in face */
#ifndef CT_DRAW_GLYPHS
   CFDictionaryRef attr_dict;  /* Reused for every glyph */
#endif
   /* The A16 cell's color space, made once rather than per glyph */
   CGColorSpaceRef gray;
   struct font_line_metrics line_metrics;
   float cached_ascent;
   /* The cell every glyph is drawn into, packed. */
   unsigned cell_dims;
   /* One context over the whole atlas, drawn into for every glyph and
    * made again only when the atlas moves (it grows, or the video
    * driver places it); the buffer, size and format it was made for */
   CGContextRef atlas_ctx;
   uint8_t *atlas_base;
   unsigned atlas_dims;
   enum font_atlas_format atlas_fmt;
} ct_face_t;

static void font_rasterizer_ct_free(void *data)
{
   ct_face_t *self = (ct_face_t*)data;

   if (!self)
      return;
   if (self->font_face)
      CFRelease(self->font_face);
#ifndef CT_DRAW_GLYPHS
   if (self->attr_dict)
      CFRelease(self->attr_dict);
#endif
   if (self->atlas_ctx)
      CGContextRelease(self->atlas_ctx);
   if (self->gray)
      CGColorSpaceRelease(self->gray);
   free(self->strokes);
   free(self);
}

/* UTF-16 encoding of a codepoint: one unit for the BMP, a surrogate
 * pair beyond it. 0 for a value that is not a scalar value. */
static CFIndex ct_utf16(uint32_t code, UniChar *utf16)
{
   if (code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
      return 0;
   if (code > 0xFFFF)
   {
      uint32_t v = code - 0x10000;
      utf16[0]   = (UniChar)(0xD800 + (v >> 10));
      utf16[1]   = (UniChar)(0xDC00 + (v & 0x3FF));
      return 2;
   }
   utf16[0] = (UniChar)code;
   return 1;
}

static unsigned font_rasterizer_ct_glyph_index(void *data, uint32_t code)
{
   CGGlyph glyphs[2];
   UniChar utf16[2];
   ct_face_t *self = (ct_face_t*)data;
   CFIndex len     = ct_utf16(code, utf16);

   if (self->strokes)
      return stroke_lookup(code);
   if (!len || !CTFontGetGlyphsForCharacters(self->font_face, utf16,
            glyphs, len))
      return 0;
   /* Offset by one so that glyph 0 still reads as present */
   return (unsigned)glyphs[0] + 1;
}

/* The whole cell is cleared, not only the box a glyph is drawn in: a
 * quad's linear filter also reads the texels just outside its box */
static void ct_clear_cell(uint8_t *dst, unsigned pitch,
      unsigned cell_dims, size_t esz)
{
   unsigned r;
   unsigned cell_w = VIDEO_SCALE_W(cell_dims);
   unsigned cell_h = VIDEO_SCALE_H(cell_dims);
   for (r = 0; r < cell_h; r++)
      memset(dst + (size_t)r * pitch * esz, 0, (size_t)cell_w * esz);
}

/* The missing-glyph mark: a rectangle inset into a font-size box at
 * the cell's top left, so the padding leaves its size and advance as
 * they were */
static void ct_render_missing(ct_face_t *self, uint8_t *dst,
      unsigned pitch, unsigned cell_dims,
      enum font_atlas_format fmt, struct font_glyph *glyph)
{
   unsigned r, c;
   unsigned mark_w = VIDEO_SCALE_W(cell_dims) - 2 * CT_GLYPH_PADDING;
   unsigned mark_h = VIDEO_SCALE_H(cell_dims) - 2 * CT_GLYPH_PADDING;
   bool fmt16      = (fmt == FONT_ATLAS_FORMAT_A16);
   size_t esz      = fmt16 ? sizeof(uint16_t) : sizeof(uint8_t);

   ct_clear_cell(dst, pitch, cell_dims, esz);

   if (mark_w >= 6 && mark_h >= 6)
   {
      unsigned max_r = mark_h - 2;
      unsigned max_c = mark_w - 2;

      if (fmt16)
      {
         uint16_t *d16 = (uint16_t*)(void*)dst;
         for (r = 2; r < max_r; r++)
         {
            d16[r * pitch + 2]         = 0xFFFF;
            d16[r * pitch + max_c - 1] = 0xFFFF;
         }
         for (c = 2; c < max_c; c++)
         {
            d16[2 * pitch + c]           = 0xFFFF;
            d16[(max_r - 1) * pitch + c] = 0xFFFF;
         }
      }
      else
      {
         for (r = 2; r < max_r; r++)
         {
            dst[r * pitch + 2]         = 255;
            dst[r * pitch + max_c - 1] = 255;
         }
         for (c = 2; c < max_c; c++)
         {
            dst[2 * pitch + c]           = 255;
            dst[(max_r - 1) * pitch + c] = 255;
         }
      }
   }

   glyph->dims          = VIDEO_SCALE_PACK(mark_w, mark_h);
   glyph->draw_offset_x = 0;
   glyph->draw_offset_y = (int)floor(-self->cached_ascent);
   glyph->advance_x     = mark_w;
   glyph->advance_y     = 0;
}

/* A context drawing coverage into @w x @h samples at @dst, rows @pitch
 * samples apart (top first in memory, y = 0 the bottom row), in the
 * fill color the glyphs are drawn in */
static CGContextRef ct_context_create(ct_face_t *self, uint8_t *dst,
      unsigned w, unsigned h, unsigned pitch, enum font_atlas_format fmt)
{
   CGContextRef ctx;

   if (fmt == FONT_ATLAS_FORMAT_A16)
   {
      /* 16 bits-per-component DeviceGray, host byte order:
       * white-on-transparent gray is 16-bit coverage */
      if (!self->gray && !(self->gray = CGColorSpaceCreateDeviceGray()))
         return NULL;
      ctx = CGBitmapContextCreate(dst, w, h, 16, (size_t)pitch * 2,
            self->gray, kCGImageAlphaNone | kCGBitmapByteOrder16Host);
   }
   else
      /* 8-bit alpha-only coverage */
      ctx = CGBitmapContextCreate(dst, w, h, 8, pitch, NULL,
            kCGImageAlphaOnly);

   if (!ctx)
      return NULL;
   /* Full-white coverage in the gray context, ignored by the
    * alpha-only one */
   CGContextSetGrayFillColor(ctx, 1.0f, 1.0f);
   CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
   return ctx;
}

static void font_rasterizer_ct_atlas_bind(void *data, uint8_t *buffer,
      unsigned dims, enum font_atlas_format fmt)
{
   ct_face_t *self = (ct_face_t*)data;

   if (self->strokes)
      return;
   if (     self->atlas_ctx
         && self->atlas_base == buffer
         && self->atlas_dims == dims
         && self->atlas_fmt  == fmt)
      return;
   if (self->atlas_ctx)
      CGContextRelease(self->atlas_ctx);
   /* Without it, each glyph makes a context of its own */
   self->atlas_ctx  = buffer ? ct_context_create(self, buffer,
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), VIDEO_SCALE_W(dims),
         fmt) : NULL;
   self->atlas_base = buffer;
   self->atlas_dims = dims;
   self->atlas_fmt  = fmt;
}

static bool font_rasterizer_ct_render_glyph(void *data, uint32_t code,
      unsigned gi, uint8_t *dst, unsigned pitch, unsigned cell_dims,
      enum font_atlas_format fmt, struct font_glyph *glyph)
{
   CGGlyph glyphs[1];
   CGRect bounds;
   CGSize advance;
   CGContextRef offscreen;
   CGRect box;
   bool own_ctx;
#ifdef CT_DRAW_GLYPHS
   CGPoint pen;
#else
   UniChar utf16[2];
   CFIndex utf16_len;
   CFStringRef glyph_cfstr;
   CFAttributedStringRef attr_string;
   CTLineRef line;
#endif
   int left, bottom, right, top;
   unsigned box_w, box_h;
   ct_face_t *self = (ct_face_t*)data;
   bool fmt16      = (fmt == FONT_ATLAS_FORMAT_A16);
   size_t esz      = fmt16 ? sizeof(uint16_t) : sizeof(uint8_t);

#ifdef CT_DRAW_GLYPHS
   /* A nonzero index is only had for a valid codepoint */
   (void)code;
   if (!gi)
#else
   if (!gi || !(utf16_len = ct_utf16(code, utf16)))
#endif
   {
      ct_render_missing(self, dst, pitch, cell_dims, fmt, glyph);
      return true;
   }
   if (self->strokes)
   {
      ct_clear_cell(dst, pitch, cell_dims, esz);
      return stroke_render(self->strokes, gi,
            VIDEO_SCALE_W(self->cell_dims) - 2 * CT_GLYPH_PADDING,
            dst, pitch, cell_dims, fmt16, glyph);
   }
   glyphs[0] = (CGGlyph)(gi - 1);

   /* kCTFontDefaultOrientation was renamed kCTFontOrientationDefault
    * in 10.8; both are zero and both still work, so the value goes in
    * rather than either name. */
   CTFontGetBoundingRectsForGlyphs(self->font_face, (CTFontOrientation)0,
         glyphs, &bounds, 1);
   CTFontGetAdvancesForGlyphs(self->font_face, (CTFontOrientation)0,
         glyphs, &advance, 1);

   /* round() is C99; advances are non-negative so floor(x + 0.5)
    * is equivalent */
   glyph->advance_x     = (int)floor(advance.width + 0.5);
   glyph->advance_y     = (int)floor(advance.height + 0.5);

   /* A blank glyph (a space) has nothing to draw: no box, and none of
    * the allocations below */
   if (!(bounds.size.width > 0.0 && bounds.size.height > 0.0))
   {
      ct_clear_cell(dst, pitch, cell_dims, esz);
      glyph->dims          = 0;
      glyph->draw_offset_x = 0;
      glyph->draw_offset_y = 0;
      return true;
   }

   /* The outline's bounds out to whole pixels; y runs up from the
    * baseline, as CoreGraphics' does */
   left   = (int)floor(bounds.origin.x);
   bottom = (int)floor(bounds.origin.y);
   right  = (int)ceil(bounds.origin.x + bounds.size.width);
   top    = (int)ceil(bounds.origin.y + bounds.size.height);

   /* The glyph goes in a box at the cell's top left, as tight as its
    * outline plus the padding, so a quad covers no more than it must.
    * The pen sits at a whole pixel in the box: the outline keeps its
    * fraction of a pixel instead of being snapped onto the grid, and
    * lands exactly where the font puts it. */
   box_w = (unsigned)(right - left) + 2 * CT_GLYPH_PADDING;
   box_h = (unsigned)(top - bottom) + 2 * CT_GLYPH_PADDING;
   if (box_w > VIDEO_SCALE_W(cell_dims))
      box_w = VIDEO_SCALE_W(cell_dims);
   if (box_h > VIDEO_SCALE_H(cell_dims))
      box_h = VIDEO_SCALE_H(cell_dims);

   glyph->dims          = VIDEO_SCALE_PACK(box_w, box_h);
   /* The box's top left from the pen, y down from the baseline */
   glyph->draw_offset_x = left - CT_GLYPH_PADDING;
   glyph->draw_offset_y = CT_GLYPH_PADDING - bottom - (int)box_h;

   /* Drawn straight into the atlas: into the context over all of it,
    * clipped to the glyph's box, when there is one and the cell is in
    * it; otherwise into a context of the box's own. Rows run top first
    * in memory, and CoreGraphics' y = 0 is the bottom row. */
   own_ctx = true;
   box.origin.x    = 0;
   box.origin.y    = 0;
   box.size.width  = (CGFloat)box_w;
   box.size.height = (CGFloat)box_h;
   if (     self->atlas_ctx
         && self->atlas_fmt == fmt
         && pitch == VIDEO_SCALE_W(self->atlas_dims)
         && dst >= self->atlas_base)
   {
      size_t at   = (size_t)(dst - self->atlas_base) / esz;
      unsigned cx = (unsigned)(at % pitch);
      unsigned cy = (unsigned)(at / pitch);
      if (     cx + box_w <= pitch
            && cy + box_h <= VIDEO_SCALE_H(self->atlas_dims))
      {
         own_ctx      = false;
         box.origin.x = (CGFloat)cx;
         box.origin.y = (CGFloat)(VIDEO_SCALE_H(self->atlas_dims)
               - cy - box_h);
      }
   }
   if (own_ctx)
      offscreen = ct_context_create(self, dst, box_w, box_h, pitch, fmt);
   else
      offscreen = self->atlas_ctx;
   if (!offscreen)
      return false;

#ifndef CT_DRAW_GLYPHS
   /* Each CF/CT allocation is checked: passing NULL onwards or
    * CFRelease(NULL) would crash rather than fail. Nothing is
    * written to the cell until all of them are had. */
   line = NULL;
   if ((glyph_cfstr = CFStringCreateWithCharacters(NULL, utf16,
               utf16_len)))
   {
      attr_string = CFAttributedStringCreate(NULL, glyph_cfstr,
            self->attr_dict);
      CFRelease(glyph_cfstr);
      if (attr_string)
      {
         line = CTLineCreateWithAttributedString(attr_string);
         CFRelease(attr_string);
      }
   }
   if (!line)
   {
      if (own_ctx)
         CGContextRelease(offscreen);
      return false;
   }
#endif

   ct_clear_cell(dst, pitch, cell_dims, esz);

   if (!own_ctx)
   {
      CGContextSaveGState(offscreen);
      CGContextClipToRect(offscreen, box);
   }
#ifdef CT_DRAW_GLYPHS
   pen.x = box.origin.x + (CGFloat)(CT_GLYPH_PADDING - left);
   pen.y = box.origin.y + (CGFloat)(CT_GLYPH_PADDING - bottom);
   CTFontDrawGlyphs(self->font_face, glyphs, &pen, 1, offscreen);
#else
   CGContextSetTextPosition(offscreen,
         box.origin.x + (CGFloat)(CT_GLYPH_PADDING - left),
         box.origin.y + (CGFloat)(CT_GLYPH_PADDING - bottom));
   CTLineDraw(line, offscreen);
   CFRelease(line);
#endif
   if (own_ctx)
      CGContextRelease(offscreen);
   else
      CGContextRestoreGState(offscreen);
   return true;
}

static unsigned font_rasterizer_ct_cell_dims(void *data)
{
   return ((ct_face_t*)data)->cell_dims;
}

static void font_rasterizer_ct_get_line_metrics(void *data,
      struct font_line_metrics *metrics)
{
   *metrics = ((ct_face_t*)data)->line_metrics;
}

/* CoreGraphics calls one of these when it is done with the bytes,
 * which may be after the face is freed: a hold on the shared buffer
 * is dropped, or the copy made when the lend was declined is freed. */
static void ct_font_data_drop(void *hold, const void *data, size_t size)
{
   (void)data;
   (void)size;
   font_driver_data_drop(hold);
}

static void ct_font_data_free(void *info, const void *data, size_t size)
{
   (void)info;
   (void)size;
   free((void*)data);
}

static void *font_rasterizer_ct_init(uint8_t *font_data,
      size_t font_data_len, void *owner, unsigned face_index,
      float font_size)
{
   float ascent, descent;
   int max_glyph_size;
   CTFontRef face                 = NULL;
   CGDataProviderRef dataProvider = NULL;
   CGFontRef theCGFont            = NULL;
   ct_face_t *self                = (ct_face_t*)calloc(1, sizeof(*self));

   /* CoreText has no collection index in this path. */
   (void)face_index;

   if (!self || !(font_size >= 1.0f))
      goto error;

   /* With no font file, draw the built-in strokes directly into the
    * glyph cache. No font registration or graphics context is needed. */
   if (!font_data && !font_data_len && !owner)
   {
      unsigned px = font_size > 127.0f ? 127 : (unsigned)font_size;
      unsigned cell = px + 2 * CT_GLYPH_PADDING;
      if (!(self->strokes = (stroke_canvas*)malloc(sizeof(stroke_canvas))))
         goto error;
      self->cell_dims               = VIDEO_SCALE_PACK(cell, cell);
      self->line_metrics.ascender   = px * 0.95f;
      self->line_metrics.descender  = px * 0.25f;
      self->line_metrics.height     = px * 1.2f;
      return self;
   }
   if (!font_data || !font_data_len)
      goto error;

   /* CoreGraphics reads the lent bytes in place (mapped, where the
    * file is) under a hold of its own on @owner, dropped by its release
    * callback whenever it is done with them. Only without an owner to
    * hold are they copied. From here on the provider owns the hold or
    * the copy: releasing it lets go of them. */
   {
      void *hold = font_driver_data_hold(owner);
      if (hold)
      {
         if (!(dataProvider = CGDataProviderCreateWithData(hold,
                     font_data, font_data_len, ct_font_data_drop)))
         {
            font_driver_data_drop(hold);
            goto error;
         }
      }
      else
      {
         uint8_t *copy = (uint8_t*)malloc(font_data_len);
         if (!copy)
            goto error;
         memcpy(copy, font_data, font_data_len);
         if (!(dataProvider = CGDataProviderCreateWithData(NULL,
                     copy, font_data_len, ct_font_data_free)))
         {
            free(copy);
            goto error;
         }
      }
   }
   if (!(theCGFont = CGFontCreateWithDataProvider(dataProvider)))
      goto error;
   if (!(face = CTFontCreateWithGraphicsFont(theCGFont, font_size,
               NULL, NULL)))
      goto error;

   self->font_face = face;
   CFRetain(face);

#ifndef CT_DRAW_GLYPHS
   {
      /* C89: block-scope aggregate initializers must be constant */
      CFTypeRef values[2];
      CFStringRef keys[2];
      values[0] = face;
      keys[0]   = kCTFontAttributeName;
      /* Take the fill color from the context: required for the 16-bit
       * DeviceGray (A16) context, where the default black foreground
       * on a zeroed buffer would render nothing. */
      values[1] = kCFBooleanTrue;
      keys[1]   = kCTForegroundColorFromContextAttributeName;
      self->attr_dict = CFDictionaryCreate(NULL, (const void **)&keys,
            (const void **)&values, 2, &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks);
   }
   if (!self->attr_dict)
      goto error;
#endif

   /* Clamp the cell so the atlas stays within common GPU texture
    * limits; font_size comes from user configuration. */
   max_glyph_size = (int)font_size;
   if (max_glyph_size > 127)
      max_glyph_size = 127;
   max_glyph_size += 2 * CT_GLYPH_PADDING;
   self->cell_dims = VIDEO_SCALE_PACK(max_glyph_size, max_glyph_size);

   ascent  = CTFontGetAscent(face);
   descent = CTFontGetDescent(face);
   self->cached_ascent            = ascent;
   self->line_metrics.ascender    = ascent;
   self->line_metrics.descender   = (descent < 0.0f) ? -descent : descent;
   self->line_metrics.height      = self->line_metrics.ascender
      + self->line_metrics.descender + (float)CTFontGetLeading(face);

   CFRelease(face);
   CFRelease(dataProvider);
   CFRelease(theCGFont);
   return self;

error:
   font_rasterizer_ct_free(self);
   if (face)
      CFRelease(face);
   if (dataProvider)
      CFRelease(dataProvider);
   if (theCGFont)
      CFRelease(theCGFont);
   return NULL;
}

static const char * const *font_renderer_ct_get_default_fonts(
      const char *requested, unsigned *face_index)
{
   /* An empty candidate requests the file-free built-in face. */
   static const char * const names[] = { "", NULL };

   (void)face_index;

   /* An explicit request wins; this is only the no-path default. */
   if (requested && *requested)
      return NULL;
   return names;
}

const font_rasterizer_t coretext_font_rasterizer = {
   font_rasterizer_ct_init,
   font_rasterizer_ct_free,
   font_rasterizer_ct_glyph_index,
   font_rasterizer_ct_render_glyph,
   font_rasterizer_ct_cell_dims,
   font_rasterizer_ct_get_line_metrics,
   font_renderer_ct_get_default_fonts,
   "font_renderer_ct",
   font_rasterizer_ct_atlas_bind
};
