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
 * Returns NULL if memory runs out. */
static uint16_t *bitmapfont_sheet_rows(const unsigned char *sheet,
      size_t num_glyphs, unsigned w, unsigned h)
{
   size_t stride  = (w * h + 7) >> 3;
   unsigned wmask = (1u << w) - 1;
   uint16_t *rows = (uint16_t*)malloc(num_glyphs * h * sizeof(uint16_t));
   uint16_t *out  = rows;
   size_t g;

   if (!rows)
      return NULL;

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

   return rows;
}

/* The built-in sheet uses the same packing as the external fonts.
 * RGUI only blits row masks, so it needs no per-pixel lookup tables. */
bitmapfont_lut_t *bitmapfont_load_builtin_rows(void)
{
   size_t count = sizeof(bitmap_bin) / FONT_OFFSET(1);
   bitmapfont_lut_t *font = (bitmapfont_lut_t*)calloc(1, sizeof(*font));
   if (!font)
      return NULL;

   font->glyph_max = (uint16_t)(count - 1);
   font->rows = bitmapfont_sheet_rows(bitmap_bin, count, FONT_WIDTH, FONT_HEIGHT);
   if (!font->rows)
   {
      free(font);
      return NULL;
   }
   return font;
}

/* MACROS */
/* extended ASCII: Basic Latin + Latin-1 Supplement */
#define FONT_6X10_FILE_ENG      "bitmap6x10_eng.bin"
#define FONT_6X10_SIZE_ENG      2048
#define FONT_6X10_GLYPH_MIN_ENG 0x0
#define FONT_6X10_GLYPH_MAX_ENG 0xFF

/* Latin Supplement Extended: Latin Extended A + B */
#define FONT_6X10_FILE_LSE      "bitmap6x10_lse.bin"
#define FONT_6X10_SIZE_LSE      2688
#define FONT_6X10_GLYPH_MIN_LSE 0x100
#define FONT_6X10_GLYPH_MAX_LSE 0x24F

/* Greek and Coptic */
#define FONT_6X10_FILE_GRK      "bitmap6x10_grk.bin"
#define FONT_6X10_SIZE_GRK      1152
#define FONT_6X10_GLYPH_MIN_GRK 0x370
#define FONT_6X10_GLYPH_MAX_GRK 0x3FF

/* Cyrillic + Cyrillic Supplement */
#define FONT_6X10_FILE_CYR      "bitmap6x10_cyr.bin"
#define FONT_6X10_SIZE_CYR      2432
#define FONT_6X10_GLYPH_MIN_CYR 0x400
#define FONT_6X10_GLYPH_MAX_CYR 0x52F

/* Loads a font of the specified language
 * Returns NULL if language is invalid or
 * font file is missing */
bitmapfont_lut_t *bitmapfont_6x10_load(unsigned language)
{
   char font_dir[DIR_MAX_LENGTH];
   char font_path[PATH_MAX_LENGTH];
   const char *font_file      = NULL;
   void *bitmap_raw           = NULL;
   unsigned char *bitmap_char = NULL;
   bitmapfont_lut_t *font     = NULL;
   int64_t font_size          = 0;
   int64_t len                = 0;
   size_t glyph_min           = 0;
   size_t glyph_max           = 0;
   size_t num_glyphs          = 0;

   /* Get font file associated with
    * specified language */
   switch (language)
   {
	   /* Needed individually for any non-Latin languages */
	   case RETRO_LANGUAGE_ENGLISH:
	      font_file = FONT_6X10_FILE_ENG;
	      font_size = FONT_6X10_SIZE_ENG;
	      glyph_min = FONT_6X10_GLYPH_MIN_ENG;
	      glyph_max = FONT_6X10_GLYPH_MAX_ENG;
	      break;
	      /* All Latin alphabet languages go here */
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
#if 0
	   /* These languages are not yet added */
	   case RETRO_LANGUAGE_ROMANIAN:
	   case RETRO_LANGUAGE_CROATIAN:
	   case RETRO_LANGUAGE_SERBIAN:
	   case RETRO_LANGUAGE_WELSH:
#endif
	      font_file = FONT_6X10_FILE_LSE;
	      font_size = FONT_6X10_SIZE_LSE;
	      glyph_min = FONT_6X10_GLYPH_MIN_LSE;
	      glyph_max = FONT_6X10_GLYPH_MAX_LSE;
	      break;
	   case RETRO_LANGUAGE_GREEK:
	      font_file = FONT_6X10_FILE_GRK;
	      font_size = FONT_6X10_SIZE_GRK;
	      glyph_min = FONT_6X10_GLYPH_MIN_GRK;
	      glyph_max = FONT_6X10_GLYPH_MAX_GRK;
	      break;
	   case RETRO_LANGUAGE_RUSSIAN:
	   case RETRO_LANGUAGE_UKRAINIAN:
	   case RETRO_LANGUAGE_BELARUSIAN:
	      font_file = FONT_6X10_FILE_CYR;
	      font_size = FONT_6X10_SIZE_CYR;
	      glyph_min = FONT_6X10_GLYPH_MIN_CYR;
	      glyph_max = FONT_6X10_GLYPH_MAX_CYR;
	      break;
	   default:
	      break;
   }

   /* Sanity check: should only trigger on bug */
   if (!font_file || !*font_file)
      goto error;

   /* Get font path */
   fill_pathname_application_special(font_dir, sizeof(font_dir),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_RGUI_FONT);
   fill_pathname_join_special(font_path, font_dir, font_file,
         sizeof(font_path));

   /* Attempt to read bitmap file */
   if (!rzipstream_read_file(font_path, &bitmap_raw, &len))
      goto error;

   /* Ensure that we have the correct number
    * of bytes */
   if (len != font_size)
      goto error;

   bitmap_char = (unsigned char *)bitmap_raw;
   num_glyphs  = (glyph_max - glyph_min) + 1;

   /* Initialise font struct */
   if (!(font = (bitmapfont_lut_t*)calloc(1, sizeof(bitmapfont_lut_t))))
      goto error;

   font->glyph_min = glyph_min;
   font->glyph_max = glyph_max;

   if (!(font->rows = bitmapfont_sheet_rows(bitmap_char, num_glyphs,
         FONT_6X10_WIDTH, FONT_6X10_HEIGHT)))
      goto error;

   /* Clean up */
   free(bitmap_raw);

   return font;

error:
   if (bitmap_raw)
      free(bitmap_raw);

   if (font)
      bitmapfont_free_lut(font);

   return NULL;
}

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



#define FONT_10X10_FILE_ENG      "bitmap10x10_eng.bin"
#define FONT_10X10_SIZE_ENG      3328
#define FONT_10X10_GLYPH_MIN_ENG 0x0
#define FONT_10X10_GLYPH_MAX_ENG 0xFF

#define FONT_10X10_FILE_CHN      "bitmap10x10_chn.bin"
#define FONT_10X10_SIZE_CHN      272896
#define FONT_10X10_GLYPH_MIN_CHN 0x4E00
#define FONT_10X10_GLYPH_MAX_CHN 0x9FFF

#define FONT_10X10_FILE_JPN      "bitmap10x10_jpn.bin"
#define FONT_10X10_SIZE_JPN      3328
#define FONT_10X10_GLYPH_MIN_JPN 0x3000
#define FONT_10X10_GLYPH_MAX_JPN 0x30FF

#define FONT_10X10_FILE_KOR      "bitmap10x10_kor.bin"
#define FONT_10X10_SIZE_KOR      145236
#define FONT_10X10_GLYPH_MIN_KOR 0xAC00
#define FONT_10X10_GLYPH_MAX_KOR 0xD7A3

#define FONT_10X10_FILE_RUS      "bitmap10x10_rus.bin"
#define FONT_10X10_SIZE_RUS      1248
#define FONT_10X10_GLYPH_MIN_RUS 0x400
#define FONT_10X10_GLYPH_MAX_RUS 0x45F


static void bitmapfont_10x10_path(char *path, size_t size, const char *file)
{
   char dir[DIR_MAX_LENGTH];
   fill_pathname_application_special(dir, sizeof(dir),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_RGUI_FONT);
   fill_pathname_join_special(path, dir, file, size);
}

static bitmapfont_lut_t *bitmapfont_10x10_read(const char *font_path,
      int64_t font_size, size_t glyph_min, size_t glyph_max)
{
   void *bitmap_raw           = NULL;
   unsigned char *bitmap_char = NULL;
   bitmapfont_lut_t *font     = NULL;
   int64_t len                = 0;
   size_t num_glyphs          = 0;

   /* Attempt to read bitmap file */
   if (!rzipstream_read_file(font_path, &bitmap_raw, &len))
      goto error;

   /* Ensure that we have the correct number
    * of bytes */
   if (len != font_size)
      goto error;

   bitmap_char = (unsigned char *)bitmap_raw;
   num_glyphs  = (glyph_max - glyph_min) + 1;

   /* Initialise font struct */
   if (!(font = (bitmapfont_lut_t*)calloc(1, sizeof(bitmapfont_lut_t))))
      goto error;

   font->glyph_min = glyph_min;
   font->glyph_max = glyph_max;

   if (!(font->rows = bitmapfont_sheet_rows(bitmap_char, num_glyphs,
         FONT_10X10_WIDTH, FONT_10X10_HEIGHT)))
      goto error;

   /* Clean up */
   free(bitmap_raw);

   return font;

error:
   if (bitmap_raw)
      free(bitmap_raw);

   if (font)
      bitmapfont_free_lut(font);

   return NULL;
}

bitmapfont_lut_t *bitmapfont_10x10_load(unsigned language)
{
   char font_path[PATH_MAX_LENGTH];
   const char *font_file;
   int64_t font_size;
   size_t glyph_min, glyph_max;

   /* Get font file associated with
    * specified language */
   switch (language)
   {
      case RETRO_LANGUAGE_ENGLISH:
         font_file = FONT_10X10_FILE_ENG;
         font_size = FONT_10X10_SIZE_ENG;
         glyph_min = FONT_10X10_GLYPH_MIN_ENG;
         glyph_max = FONT_10X10_GLYPH_MAX_ENG;
         break;
      case RETRO_LANGUAGE_CHINESE_SIMPLIFIED:
      case RETRO_LANGUAGE_CHINESE_TRADITIONAL:
         font_file = FONT_10X10_FILE_CHN;
         font_size = FONT_10X10_SIZE_CHN;
         glyph_min = FONT_10X10_GLYPH_MIN_CHN;
         glyph_max = FONT_10X10_GLYPH_MAX_CHN;
         break;
      case RETRO_LANGUAGE_JAPANESE:
         font_file = FONT_10X10_FILE_JPN;
         font_size = FONT_10X10_SIZE_JPN;
         glyph_min = FONT_10X10_GLYPH_MIN_JPN;
         glyph_max = FONT_10X10_GLYPH_MAX_JPN;
         break;
      case RETRO_LANGUAGE_KOREAN:
         font_file = FONT_10X10_FILE_KOR;
         font_size = FONT_10X10_SIZE_KOR;
         glyph_min = FONT_10X10_GLYPH_MIN_KOR;
         glyph_max = FONT_10X10_GLYPH_MAX_KOR;
         break;
      case RETRO_LANGUAGE_RUSSIAN:
         font_file = FONT_10X10_FILE_RUS;
         font_size = FONT_10X10_SIZE_RUS;
         glyph_min = FONT_10X10_GLYPH_MIN_RUS;
         glyph_max = FONT_10X10_GLYPH_MAX_RUS;
         break;
      default:
         return NULL;
   }

   bitmapfont_10x10_path(font_path, sizeof(font_path), font_file);
   return bitmapfont_10x10_read(font_path, font_size, glyph_min, glyph_max);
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
   job->font = bitmapfont_10x10_read(job->path, FONT_10X10_SIZE_CHN,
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
