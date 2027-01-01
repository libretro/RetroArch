/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2020 - Daniel De Matteis
 *  Copyright (C) 2019-2020 - James Leaver
 *  Copyright (C) 2020-2022 - trngaje
 *  Copyright (C)      2022 - Michael Burgardt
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

#include "rgui_bitmapfont.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <boolean.h>

#include <string/stdstring.h>
#include <file/file_path.h>
#include <streams/rzip_stream.h>
#include <retro_miscellaneous.h>
#if defined(HAVE_THREADS) && defined(HAVE_LANGEXTRA)
#include <rthreads/rthreads.h>
#endif

#include "../../file_path_special.h"

/* Glyph rows straight from a sheet as stored on disk: glyphs one after
 * another, w * h bits each, least significant bit first. Bit i of a
 * row is column i, as bitmapfont_lut_t's rows want (w up to 16).
 */
static void bitmapfont_sheet_rows(const unsigned char *sheet,
      size_t num_glyphs, unsigned w, unsigned h, uint16_t *out)
{
   size_t stride  = (w * h + 7) >> 3;
   unsigned wmask = (1u << w) - 1;
   size_t g;

   for (g = 0; g < num_glyphs; g++, sheet += stride)
   {
      unsigned j, bit = 0;
      for (j = 0; j < h; j++, bit += w)
      {
         /* a row spans at most three bytes; none past the glyph */
         size_t b   = bit >> 3;
         uint32_t v = sheet[b];
         if (b + 1 < stride)
            v |= (uint32_t)sheet[b + 1] << 8;
         if (b + 2 < stride)
            v |= (uint32_t)sheet[b + 2] << 16;
         *out++ = (uint16_t)((v >> (bit & 7)) & wmask);
      }
   }
}

/* RGUI only blits row masks, so it needs no per-pixel lookup tables. */
bitmapfont_lut_t *bitmapfont_load_builtin_rows(void)
{
   size_t count = BITMAPFONT_GLYPHS;
   bitmapfont_lut_t *font = (bitmapfont_lut_t*)calloc(1, sizeof(*font));
   if (!font)
      return NULL;

   font->glyph_max = (uint16_t)(count - 1);
   font->rows = (uint16_t*)malloc(count * FONT_HEIGHT * sizeof(uint16_t));
   if (!font->rows)
   {
      free(font);
      return NULL;
   }
   bitmapfont_generate_builtin16(font->rows);
   return font;
}

/* Glyph ranges and dimensions come from the fixed sheet definitions. */
static bitmapfont_lut_t *bitmapfont_read_sheet(const char *path,
      unsigned w, unsigned h, size_t glyph_min, size_t glyph_max)
{
   size_t count = glyph_max - glyph_min + 1;
   size_t bytes = count * ((w * h + 7) >> 3);
   size_t capacity = count * h * sizeof(uint16_t);
   const uint8_t *sheet = NULL;
   bitmapfont_lut_t *font = NULL;
   rzipstream_t *stream = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
   int64_t got = 0;

   if (!stream)
      return NULL;
   if (rzipstream_get_size(stream) != (int64_t)bytes || bytes > capacity)
      goto error;
   if (!(font = (bitmapfont_lut_t*)calloc(1, sizeof(*font))))
      goto error;
   font->glyph_min = glyph_min;
   font->glyph_max = glyph_max;
   if (!(font->rows = (uint16_t*)malloc(capacity)))
      goto error;

   /* Borrow a contiguous raw sheet until close. For RZIP let the
    * decoder write directly into the tail of the row allocation.
    * Unpacking walks forwards: each 16-bit store ends no later
    * than the next unread row, including the final padded glyph. */
   if (!rzipstream_is_compressed(stream))
      got = rzipstream_view(stream, bytes, &sheet);
   if (got != (int64_t)bytes)
   {
      uint8_t *packed = (uint8_t*)font->rows + capacity - bytes;
      size_t used = got > 0 ? (size_t)got : 0;
      if (used > bytes || (used && !sheet))
         goto error;
      if (used)
         memcpy(packed, sheet, used);
      while (used < bytes)
      {
         got = rzipstream_read(stream, packed + used, bytes - used);
         if (got <= 0 || got > (int64_t)(bytes - used))
            goto error;
         used += (size_t)got;
      }
      sheet = packed;
   }
   if (!sheet)
      goto error;
   bitmapfont_sheet_rows(sheet, count, w, h, font->rows);
   if (rzipstream_close(stream) == 0)
      return font;
   bitmapfont_free_lut(font);
   return NULL;

error:
   rzipstream_close(stream);
   bitmapfont_free_lut(font);
   return NULL;
}

#ifdef HAVE_LANGEXTRA
#include "rgui_strokes.h"
#if defined(HAVE_STROKE_FALLBACK) && !defined(WIIU)
#include <encodings/deflate.h>
#include "rgui_cjk.h"

static bitmapfont_lut_t *bitmapfont_cjk_fallback(size_t first, size_t last,
      const uint8_t *data, size_t len)
{
   size_t count = last - first + 1;
   size_t bytes = count * 13;
   size_t capacity = count * 10 * sizeof(uint16_t);
   size_t read, written;
   int status;
   void *stream;
   uint8_t *packed;
   bitmapfont_lut_t *font = (bitmapfont_lut_t*)calloc(1, sizeof(*font));
   if (!font)
      return NULL;
   font->glyph_min = (uint16_t)first;
   font->glyph_max = (uint16_t)last;
   if (!(font->rows = (uint16_t*)malloc(capacity)) ||
       !(stream = rinflate_new(15)))
      goto error;
   /* Expand in place just like an installed RZIP sheet. */
   packed = (uint8_t*)font->rows + capacity - bytes;
   rinflate_set_in(stream, data, len);
   rinflate_set_out(stream, packed, bytes);
   status = rinflate_process(stream, &read, &written);
   rinflate_free(stream);
   if (status != RDEFLATE_PROCESS_END || written != bytes)
      goto error;
   bitmapfont_sheet_rows(packed, count, 10, 10, font->rows);
   bitmapfont_fill_cjk_strokes(font);
   return font;
error:
   bitmapfont_free_lut(font);
   return NULL;
}
#endif

static bitmapfont_lut_t *bitmapfont_draw_sheet(
      size_t first, size_t last, void (*draw)(uint16_t*))
{
   bitmapfont_lut_t *font = (bitmapfont_lut_t*)calloc(1, sizeof(*font));
   if (!font)
      return NULL;
   font->rows = (uint16_t*)malloc((last - first + 1) * 10 * sizeof(uint16_t));
   if (!font->rows)
   {
      free(font);
      return NULL;
   }
   font->glyph_min = (uint16_t)first;
   font->glyph_max = (uint16_t)last;
   draw(font->rows);
   return font;
}
#endif

/* MACROS */
/* extended ASCII: Basic Latin + Latin-1 Supplement */
#define FONT_6X10_GLYPH_MIN_ENG 0x0
#define FONT_6X10_GLYPH_MAX_ENG 0xFF

/* Latin Supplement Extended: Latin Extended A + B */
#define FONT_6X10_GLYPH_MIN_LSE 0x100
#define FONT_6X10_GLYPH_MAX_LSE 0x24F

/* Greek and Coptic */
#define FONT_6X10_GLYPH_MIN_GRK 0x370
#define FONT_6X10_GLYPH_MAX_GRK 0x3FF

/* Cyrillic + Cyrillic Supplement */
#define FONT_6X10_GLYPH_MIN_CYR 0x400
#define FONT_6X10_GLYPH_MAX_CYR 0x52F

/* Loads a font of the specified language
 * Returns NULL if no suitable font is available. */
bitmapfont_lut_t *bitmapfont_6x10_load(unsigned language)
{
   switch (language)
   {
#ifdef HAVE_LANGEXTRA
      case RETRO_LANGUAGE_ENGLISH:
         return bitmapfont_draw_sheet(FONT_6X10_GLYPH_MIN_ENG,
               FONT_6X10_GLYPH_MAX_ENG, bitmap6x10_eng);
      case RETRO_LANGUAGE_FRENCH:
      case RETRO_LANGUAGE_SPANISH:
      case RETRO_LANGUAGE_GERMAN:
      case RETRO_LANGUAGE_ITALIAN:
      case RETRO_LANGUAGE_DUTCH:
      case RETRO_LANGUAGE_PORTUGUESE_BRAZIL:
      case RETRO_LANGUAGE_PORTUGUESE_PORTUGAL:
      case RETRO_LANGUAGE_ESPERANTO:
      case RETRO_LANGUAGE_POLISH:
      case RETRO_LANGUAGE_VIETNAMESE:
      case RETRO_LANGUAGE_TURKISH:
      case RETRO_LANGUAGE_SLOVAK:
      case RETRO_LANGUAGE_ASTURIAN:
      case RETRO_LANGUAGE_FINNISH:
      case RETRO_LANGUAGE_INDONESIAN:
      case RETRO_LANGUAGE_SWEDISH:
      case RETRO_LANGUAGE_CZECH:
      case RETRO_LANGUAGE_HUNGARIAN:
      case RETRO_LANGUAGE_IRISH:
         return bitmapfont_draw_sheet(FONT_6X10_GLYPH_MIN_LSE,
               FONT_6X10_GLYPH_MAX_LSE, bitmap6x10_lse);
      case RETRO_LANGUAGE_RUSSIAN:
      case RETRO_LANGUAGE_UKRAINIAN:
      case RETRO_LANGUAGE_BELARUSIAN:
         return bitmapfont_draw_sheet(FONT_6X10_GLYPH_MIN_CYR,
               FONT_6X10_GLYPH_MAX_CYR, bitmap6x10_cyr);
      case RETRO_LANGUAGE_GREEK:
         return bitmapfont_draw_sheet(FONT_6X10_GLYPH_MIN_GRK,
               FONT_6X10_GLYPH_MAX_GRK, bitmap6x10_grk);
#endif
      default:
         return NULL;
   }
}

#define FONT_10X10_GLYPH_MIN_ENG 0x0
#define FONT_10X10_GLYPH_MAX_ENG 0xFF

#define FONT_10X10_FILE_CHN      "bitmap10x10_chn.bin"
#define FONT_10X10_GLYPH_MIN_CHN 0x4E00
#define FONT_10X10_GLYPH_MAX_CHN 0x9FFF

#define FONT_10X10_GLYPH_MIN_JPN 0x3000
#define FONT_10X10_GLYPH_MAX_JPN 0x30FF

#define FONT_10X10_FILE_KOR      "bitmap10x10_kor.bin"
#define FONT_10X10_GLYPH_MIN_KOR 0xAC00
#define FONT_10X10_GLYPH_MAX_KOR 0xD7A3

#define FONT_10X10_GLYPH_MIN_RUS 0x400
#define FONT_10X10_GLYPH_MAX_RUS 0x45F


static void bitmapfont_10x10_path(char *path, size_t size, const char *file)
{
   char dir[DIR_MAX_LENGTH];
   fill_pathname_application_special(dir, sizeof(dir),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_RGUI_FONT);
   fill_pathname_join_special(path, dir, file, size);
}

bitmapfont_lut_t *bitmapfont_10x10_load(unsigned language)
{
   char font_path[PATH_MAX_LENGTH];
   const char *font_file;
   size_t glyph_min, glyph_max;

   switch (language)
   {
#ifdef HAVE_LANGEXTRA
      case RETRO_LANGUAGE_ENGLISH:
         return bitmapfont_draw_sheet(FONT_10X10_GLYPH_MIN_ENG,
               FONT_10X10_GLYPH_MAX_ENG, bitmap10x10_eng);
      case RETRO_LANGUAGE_RUSSIAN:
         return bitmapfont_draw_sheet(FONT_10X10_GLYPH_MIN_RUS,
               FONT_10X10_GLYPH_MAX_RUS, bitmap10x10_rus);
      case RETRO_LANGUAGE_JAPANESE:
         return bitmapfont_draw_sheet(FONT_10X10_GLYPH_MIN_JPN,
               FONT_10X10_GLYPH_MAX_JPN, bitmap10x10_jpn);
#endif
      case RETRO_LANGUAGE_CHINESE_SIMPLIFIED:
      case RETRO_LANGUAGE_CHINESE_TRADITIONAL:
         font_file = FONT_10X10_FILE_CHN;
         glyph_min = FONT_10X10_GLYPH_MIN_CHN;
         glyph_max = FONT_10X10_GLYPH_MAX_CHN;
         break;
      case RETRO_LANGUAGE_KOREAN:
         font_file = FONT_10X10_FILE_KOR;
         glyph_min = FONT_10X10_GLYPH_MIN_KOR;
         glyph_max = FONT_10X10_GLYPH_MAX_KOR;
         break;
      default:
         return NULL;
   }

   bitmapfont_10x10_path(font_path, sizeof(font_path), font_file);
   {
      bitmapfont_lut_t *font = bitmapfont_read_sheet(font_path,
            FONT_10X10_WIDTH, FONT_10X10_HEIGHT, glyph_min, glyph_max);
#if defined(HAVE_LANGEXTRA) && defined(HAVE_STROKE_FALLBACK) && !defined(WIIU)
      if (!font)
      {
         if (language == RETRO_LANGUAGE_KOREAN)
            return bitmapfont_cjk_fallback(glyph_min, glyph_max,
                  bitmap10x10_kor_menu, sizeof(bitmap10x10_kor_menu));
         return bitmapfont_cjk_fallback(glyph_min, glyph_max,
               bitmap10x10_chn_menu, sizeof(bitmap10x10_chn_menu));
      }
#endif
      return font;
   }
}

#if defined(HAVE_THREADS) && defined(HAVE_LANGEXTRA)
struct bitmapfont_preload
{
   sthread_t *thread;
   bitmapfont_lut_t *font;
   char path[PATH_MAX_LENGTH];
};

static void bitmapfont_han_worker(void *data)
{
   struct bitmapfont_preload *job = (struct bitmapfont_preload*)data;
   job->font = bitmapfont_read_sheet(job->path, FONT_10X10_WIDTH, FONT_10X10_HEIGHT,
         FONT_10X10_GLYPH_MIN_CHN, FONT_10X10_GLYPH_MAX_CHN);
}

struct bitmapfont_preload *bitmapfont_han_begin(void)
{
   struct bitmapfont_preload *job =
         (struct bitmapfont_preload*)calloc(1, sizeof(*job));
   if (!job)
      return NULL;
   bitmapfont_10x10_path(job->path, sizeof(job->path), FONT_10X10_FILE_CHN);
   if (!strstr(job->path, "://")
         && (job->thread = sthread_create(bitmapfont_han_worker, job)))
      return job;
   free(job);
   return NULL;
}

bitmapfont_lut_t *bitmapfont_han_take(struct bitmapfont_preload *job)
{
   char path[PATH_MAX_LENGTH];
   bitmapfont_lut_t *font;
   if (!job || !job->thread)
      return NULL;
   sthread_join(job->thread);
   job->thread = NULL;
   bitmapfont_10x10_path(path, sizeof(path), FONT_10X10_FILE_CHN);
   if (strcmp(path, job->path))
      return NULL;
   font = job->font;
   job->font = NULL;
   return font;
}

void bitmapfont_han_end(struct bitmapfont_preload *job)
{
   if (!job)
      return;
   if (job->thread)
      sthread_join(job->thread);
   bitmapfont_free_lut(job->font);
   free(job);
}
#endif
