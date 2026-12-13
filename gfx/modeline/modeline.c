/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2021 - Chris Kennedy, Antonio Giner,
 *                            Alexandre Wodarczyk, Gil Delescluse
 *  Copyright (C) 2026 - The RetroArch team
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <float.h>
#include <math.h>
#include <ctype.h>
#include <locale.h>

#include <compat/strl.h>
#include <string/stdstring.h>

#include "modeline_core.h"
#include "modeline_monitor.h"
#include "modeline_list.h"
#include "modeline_ini.h"
#include "modeline_edid.h"

#ifndef MODELINE_STANDALONE
#include <streams/file_stream.h>
#include <file/file_path.h>
#include "../../verbosity.h"
#endif

/* Every piece builds by default. A test that wants only some defines
 * MODELINE_ONLY and a MODELINE_WITH_<piece> per piece wanted, of
 * CORE, MONITOR, LIST, INI and EDID. */

#if !defined(MODELINE_ONLY) || defined(MODELINE_WITH_MONITOR)
/* One preset: up to six range lines, NULL-terminated. */
typedef struct
{
   const char *name;
   const char *alias;
   const char *lines[7];
} modeline_preset_t;

static const modeline_preset_t modeline_presets[] = {
   /* PAL TV - 50 Hz/625 */
   { "pal", NULL,
      {
         "15625.00-15625.00, 50.00-50.00, 1.500, 4.700, 5.800, 0.064, 0.160, 1.056, 0, 0, 192, 288, 448, 576",
         NULL
      }
   },
   /* NTSC TV - 60 Hz/525 */
   { "ntsc", NULL,
      {
         "15734.26-15734.26, 59.94-59.94, 1.500, 4.700, 4.700, 0.191, 0.191, 0.953, 0, 0, 192, 240, 448, 480",
         NULL
      }
   },
   /* Generic 15.7 kHz */
   { "generic_15", NULL,
      {
         "15625-15750, 49.50-65.00, 2.000, 4.700, 8.000, 0.064, 0.192, 1.024, 0, 0, 192, 288, 448, 576",
         NULL
      }
   },
   /* Arcade 15.7 kHz - standard resolution */
   { "arcade_15", NULL,
      {
         "15625-16200, 49.50-65.00, 2.000, 4.700, 8.000, 0.064, 0.192, 1.024, 0, 0, 192, 288, 448, 576",
         NULL
      }
   },
   /* Arcade 15.7-16.5 kHz - extended resolution */
   { "arcade_15ex", NULL,
      {
         "15625-16500, 49.50-65.00, 2.000, 4.700, 8.000, 0.064, 0.192, 1.024, 0, 0, 192, 288, 448, 576",
         NULL
      }
   },
   /* Arcade 25.0 kHz - medium resolution */
   { "arcade_25", NULL,
      {
         "24960-24960, 49.50-65.00, 0.800, 4.000, 3.200, 0.080, 0.200, 1.000, 0, 0, 384, 400, 768, 800",
         NULL
      }
   },
   /* Arcade 31.5 kHz - medium resolution */
   { "arcade_31", NULL,
      {
         "31400-31500, 49.50-65.00, 0.940, 3.770, 1.890, 0.349, 0.064, 1.017, 0, 0, 400, 512, 0, 0",
         NULL
      }
   },
   /* Arcade 15.7/25.0 kHz - dual-sync */
   { "arcade_15_25", NULL,
      {
         "15625-16200, 49.50-65.00, 2.000, 4.700, 8.000, 0.064, 0.192, 1.024, 0, 0, 192, 288, 448, 576",
         "24960-24960, 49.50-65.00, 0.800, 4.000, 3.200, 0.080, 0.200, 1.000, 0, 0, 384, 400, 768, 800",
         NULL
      }
   },
   /* Arcade 15.7/31.5 kHz - dual-sync */
   { "arcade_15_31", NULL,
      {
         "15625-16200, 49.50-65.00, 2.000, 4.700, 8.000, 0.064, 0.192, 1.024, 0, 0, 192, 288, 448, 576",
         "31400-31500, 49.50-65.00, 0.940, 3.770, 1.890, 0.349, 0.064, 1.017, 0, 0, 400, 512, 0, 0",
         NULL
      }
   },
   /* Arcade 15.7/25.0/31.5 kHz - tri-sync */
   { "arcade_15_25_31", NULL,
      {
         "15625-16200, 49.50-65.00, 2.000, 4.700, 8.000, 0.064, 0.192, 1.024, 0, 0, 192, 288, 448, 576",
         "24960-24960, 49.50-65.00, 0.800, 4.000, 3.200, 0.080, 0.200, 1.000, 0, 0, 384, 400, 768, 800",
         "31400-31500, 49.50-65.00, 0.940, 3.770, 1.890, 0.349, 0.064, 1.017, 0, 0, 400, 512, 0, 0",
         NULL
      }
   },
   /* Makvision 2929D */
   { "m2929", NULL,
      {
         "30000-40000, 47.00-90.00, 0.600, 2.500, 2.800, 0.032, 0.096, 0.448, 0, 0, 384, 640, 0, 0",
         NULL
      }
   },
   /* Wells Gardner D9800, D9400 */
   { "d9800", "d9400",
      {
         "15250-18000, 40-80, 2.187, 4.688, 6.719, 0.190, 0.191, 1.018, 0, 0, 224, 288, 448, 576",
         "18001-19000, 40-80, 2.187, 4.688, 6.719, 0.140, 0.191, 0.950, 0, 0, 288, 320, 0, 0",
         "20501-29000, 40-80, 2.910, 3.000, 4.440, 0.451, 0.164, 1.048, 0, 0, 320, 384, 0, 0",
         "29001-32000, 40-80, 0.636, 3.813, 1.906, 0.318, 0.064, 1.048, 0, 0, 384, 480, 0, 0",
         "32001-34000, 40-80, 0.636, 3.813, 1.906, 0.020, 0.106, 0.607, 0, 0, 480, 576, 0, 0",
         "34001-38000, 40-80, 1.000, 3.200, 2.200, 0.020, 0.106, 0.607, 0, 0, 576, 600, 0, 0",
         NULL
      }
   },
   /* Wells Gardner D9200 */
   { "d9200", NULL,
      {
         "15250-16500, 40-80, 2.187, 4.688, 6.719, 0.190, 0.191, 1.018, 0, 0, 224, 288, 448, 576",
         "23900-24420, 40-80, 2.910, 3.000, 4.440, 0.451, 0.164, 1.148, 0, 0, 384, 400, 0, 0",
         "31000-32000, 40-80, 0.636, 3.813, 1.906, 0.318, 0.064, 1.048, 0, 0, 400, 512, 0, 0",
         "37000-38000, 40-80, 1.000, 3.200, 2.200, 0.020, 0.106, 0.607, 0, 0, 512, 600, 0, 0",
         NULL
      }
   },
   /* Wells Gardner K7000 */
   { "k7000", NULL,
      {
         "15625-15800, 49.50-63.00, 2.000, 4.700, 8.000, 0.064, 0.160, 1.056, 0, 0, 192, 288, 448, 576",
         NULL
      }
   },
   /* Wells Gardner 25K7131 */
   { "k7131", NULL,
      {
         "15625-16670, 49.5-65, 2.000, 4.700, 8.000, 0.064, 0.160, 1.056, 0, 0, 192, 288, 448, 576",
         NULL
      }
   },
   /* Wei-Ya M3129 */
   { "m3129", NULL,
      {
         "15250-16500, 40-80, 2.187, 4.688, 6.719, 0.190, 0.191, 1.018, 1, 1, 192, 288, 448, 576",
         "23900-24420, 40-80, 2.910, 3.000, 4.440, 0.451, 0.164, 1.048, 1, 1, 384, 400, 0, 0",
         "31000-32000, 40-80, 0.636, 3.813, 1.906, 0.318, 0.064, 1.048, 1, 1, 400, 512, 0, 0",
         NULL
      }
   },
   /* Hantarex MTC 9110 */
   { "h9110", "polo",
      {
         "15625-16670, 49.5-65, 2.000, 4.700, 8.000, 0.064, 0.160, 1.056, 0, 0, 192, 288, 448, 576",
         NULL
      }
   },
   /* Hantarex Polostar 25 */
   { "pstar", NULL,
      {
         "15700-15800, 50-65, 1.800, 0.400, 7.400, 0.064, 0.160, 1.056, 0, 0, 192, 256, 0, 0",
         "16200-16300, 50-65, 0.200, 0.400, 8.000, 0.040, 0.040, 0.640, 0, 0, 256, 264, 512, 528",
         "25300-25400, 50-65, 0.200, 0.400, 8.000, 0.040, 0.040, 0.640, 0, 0, 384, 400, 768, 800",
         "31500-31600, 50-65, 0.170, 0.350, 5.500, 0.040, 0.040, 0.640, 0, 0, 400, 512, 0, 0",
         NULL
      }
   },
   /* Nanao MS-2930, MS-2931 */
   { "ms2930", NULL,
      {
         "15450-16050, 50-65, 3.190, 4.750, 6.450, 0.191, 0.191, 1.164, 0, 0, 192, 288, 448, 576",
         "23900-24900, 50-65, 2.870, 3.000, 4.440, 0.451, 0.164, 1.148, 0, 0, 384, 400, 0, 0",
         "31000-32000, 50-65, 0.330, 3.580, 1.750, 0.316, 0.063, 1.137, 0, 0, 480, 512, 0, 0",
         NULL
      }
   },
   /* Nanao MS9-29 */
   { "ms929", NULL,
      {
         "15450-16050, 50-65, 3.910, 4.700, 6.850, 0.190, 0.191, 1.018, 0, 0, 192, 288, 448, 576",
         "23900-24900, 50-65, 2.910, 3.000, 4.440, 0.451, 0.164, 1.048, 0, 0, 384, 400, 0, 0",
         NULL
      }
   },
   /* Rodotron 666B-29 */
   { "r666b", NULL,
      {
         "15450-16050, 50-65, 3.190, 4.750, 6.450, 0.191, 0.191, 1.164, 0, 0, 192, 288, 448, 576",
         "23900-24900, 50-65, 2.870, 3.000, 4.440, 0.451, 0.164, 1.148, 0, 0, 384, 400, 0, 0",
         "31000-32500, 50-65, 0.330, 3.580, 1.750, 0.316, 0.063, 1.137, 0, 0, 400, 512, 0, 0",
         NULL
      }
   },
   /* PC CRT 31kHz/120Hz */
   { "pc_31_120", NULL,
      {
         "31400-31600, 100-130, 0.671, 2.683, 3.353, 0.034, 0.101, 0.436, 0, 0, 200, 256, 0, 0",
         "31400-31600, 50-65, 0.671, 2.683, 3.353, 0.034, 0.101, 0.436, 0, 0, 400, 512, 0, 0",
         NULL
      }
   },
   /* PC CRT 70kHz/120Hz */
   { "pc_70_120", NULL,
      {
         "30000-70000, 100-130, 2.201, 0.275, 4.678, 0.063, 0.032, 0.633, 0, 0, 192, 320, 0, 0",
         "30000-70000, 50-65, 2.201, 0.275, 4.678, 0.063, 0.032, 0.633, 0, 0, 400, 1024, 0, 0",
         NULL
      }
   },
};
#endif

#if !defined(MODELINE_ONLY) || defined(MODELINE_WITH_INI)
static const char *modeline_ini_paths[] = {
   "",
#ifdef _WIN32
   ".\\",
   ".\\ini\\",
#else
   "./",
   "./ini/",
   "/etc/",
#endif
   NULL
};
#endif

#if !defined(MODELINE_ONLY) || defined(MODELINE_WITH_EDID)
/* CTA-861-H short video descriptor codes 1-107: width, height,
 * refresh, interlaced */
typedef struct
{
   uint16_t w;
   uint16_t h;
   uint8_t  hz;
   uint8_t  i;
} edid_vic_t;

static const edid_vic_t edid_vics[] = {
   {  640,  480,  60, 0 }, {  720,  480,  60, 0 }, {  720,  480,  60, 0 },
   { 1280,  720,  60, 0 }, { 1920, 1080,  60, 1 }, {  720,  480,  60, 1 },
   {  720,  480,  60, 1 }, {  720,  240,  60, 0 }, {  720,  240,  60, 0 },
   { 2880,  480,  60, 1 }, { 2880,  480,  60, 1 }, { 2880,  240,  60, 0 },
   { 2880,  240,  60, 0 }, { 1440,  480,  60, 0 }, { 1440,  480,  60, 0 },
   { 1920, 1080,  60, 0 }, {  720,  576,  50, 0 }, {  720,  576,  50, 0 },
   { 1280,  720,  50, 0 }, { 1920, 1080,  50, 1 }, {  720,  576,  50, 1 },
   {  720,  576,  50, 1 }, {  720,  288,  50, 0 }, {  720,  288,  50, 0 },
   { 2880,  576,  50, 1 }, { 2880,  576,  50, 1 }, { 2880,  288,  50, 0 },
   { 2880,  288,  50, 0 }, { 1440,  576,  50, 0 }, { 1440,  576,  50, 0 },
   { 1920, 1080,  50, 0 }, { 1920, 1080,  24, 0 }, { 1920, 1080,  25, 0 },
   { 1920, 1080,  30, 0 }, { 2880,  480,  60, 0 }, { 2880,  480,  60, 0 },
   { 2880,  576,  50, 0 }, { 2880,  576,  50, 0 }, { 1920, 1080,  50, 1 },
   { 1920, 1080, 100, 1 }, { 1280,  720, 100, 0 }, {  720,  576, 100, 0 },
   {  720,  576, 100, 0 }, {  720,  576, 100, 1 }, {  720,  576, 100, 1 },
   { 1920, 1080, 120, 1 }, { 1280,  720, 120, 0 }, {  720,  480, 120, 0 },
   {  720,  480, 120, 0 }, {  720,  480, 120, 1 }, {  720,  480, 120, 1 },
   {  720,  576, 200, 0 }, {  720,  576, 200, 0 }, {  720,  576, 200, 1 },
   {  720,  576, 200, 1 }, {  720,  480, 240, 0 }, {  720,  480, 240, 0 },
   {  720,  480, 240, 1 }, {  720,  480, 240, 1 }, { 1280,  720,  24, 0 },
   { 1280,  720,  25, 0 }, { 1280,  720,  30, 0 }, { 1920, 1080, 120, 0 },
   { 1920, 1080, 100, 0 }, { 1280,  720,  24, 0 }, { 1280,  720,  25, 0 },
   { 1280,  720,  30, 0 }, { 1280,  720,  50, 0 }, { 1280,  720,  60, 0 },
   { 1280,  720, 100, 0 }, { 1280,  720, 120, 0 }, { 1920, 1080,  24, 0 },
   { 1920, 1080,  25, 0 }, { 1920, 1080,  30, 0 }, { 1920, 1080,  50, 0 },
   { 1920, 1080,  60, 0 }, { 1920, 1080, 100, 0 }, { 1920, 1080, 120, 0 },
   { 1680,  720,  24, 0 }, { 1680,  720,  25, 0 }, { 1680,  720,  30, 0 },
   { 1680,  720,  50, 0 }, { 1680,  720,  60, 0 }, { 1680,  720, 100, 0 },
   { 1680,  720, 120, 0 }, { 2560, 1080,  24, 0 }, { 2560, 1080,  25, 0 },
   { 2560, 1080,  30, 0 }, { 2560, 1080,  50, 0 }, { 2560, 1080,  60, 0 },
   { 2560, 1080, 100, 0 }, { 2560, 1080, 120, 0 }, { 3840, 2160,  24, 0 },
   { 3840, 2160,  25, 0 }, { 3840, 2160,  30, 0 }, { 3840, 2160,  50, 0 },
   { 3840, 2160,  60, 0 }, { 4096, 2160,  24, 0 }, { 4096, 2160,  25, 0 },
   { 4096, 2160,  30, 0 }, { 4096, 2160,  50, 0 }, { 4096, 2160,  60, 0 },
   { 3840, 2160,  24, 0 }, { 3840, 2160,  25, 0 }, { 3840, 2160,  30, 0 },
   { 3840, 2160,  50, 0 }, { 3840, 2160,  60, 0 }
};
#endif

#if !defined(MODELINE_ONLY) || defined(MODELINE_WITH_CORE)
#define MODELINE_MAX(a, b) ((a) > (b) ? (a) : (b))
#define MODELINE_MIN(a, b) ((a) < (b) ? (a) : (b))

static int scale_into_range_i(int value, int lower_limit, int higher_limit)
{
   int scale;
   if (value <= 0 || lower_limit < 0 || higher_limit < lower_limit)
      return 0;
   scale = lower_limit > value ? (lower_limit - 1) / value + 1 : 1;
   return scale <= higher_limit / value ? scale : 0;
}

static int scale_into_range_d(double value, double lower_limit,
      double higher_limit)
{
   double quotient;
   int scale;
   if (!(value > 0.0 && value <= DBL_MAX && lower_limit >= 0.0
            && higher_limit >= lower_limit && higher_limit <= DBL_MAX))
      return 0;
   quotient = lower_limit / value;
   if (!(quotient <= INT_MAX)) return 0;
   scale = quotient > 1.0 ? (int)quotient : 1;
   if (value > DBL_MAX / scale) return 0;
   if (value * scale < lower_limit)
   {
      if (scale == INT_MAX || value > DBL_MAX / (scale + 1)) return 0;
      scale++;
   }
   return value * scale <= higher_limit ? scale : 0;
}

static int scale_into_aspect(int source_res, int tot_res,
      double original_monitor_aspect, double users_monitor_aspect,
      double *best_diff)
{
   int scale      = 1;
   int best_scale = 1;
   double diff    = 0;
   *best_diff     = 0;

   while (source_res * scale <= tot_res)
   {
      diff = fabs(1.0 - (users_monitor_aspect
               / ((double)tot_res / (double)(source_res * scale)
                  * original_monitor_aspect))) * 100.0;
      if (diff < *best_diff || *best_diff == 0)
      {
         *best_diff = diff;
         best_scale = scale;
      }
      scale++;
   }
   return best_scale;
}

static double max_vfreq_for_yres(int yres, video_modeline_range_t *range,
      double borders, double interlace)
{
   return range->hfreq_max / (yres / interlace
         + modeline_round_near(range->hfreq_max
            * (range->vertical_blank + borders)));
}

static int stretch_into_range(double vfreq, video_modeline_range_t *range,
      double borders, bool interlace_allowed, double *interlace)
{
   int yres, lower_limit;

   if (range->interlaced_lines_min && interlace_allowed)
   {
      yres        = range->interlaced_lines_max;
      lower_limit = range->interlaced_lines_min;
      *interlace  = 2;
   }
   else
   {
      yres        = range->progressive_lines_max;
      lower_limit = range->progressive_lines_min;
   }

   while (yres > lower_limit
         && max_vfreq_for_yres(yres, range, borders, *interlace) < vfreq)
      yres -= 8;

   return yres;
}

static int total_lines_for_yres(int yres, double vfreq,
      video_modeline_range_t *range, double borders, double interlace)
{
   int vvt = (int)MODELINE_MAX(yres / interlace
         + modeline_round_near(vfreq * yres
            / (interlace * (1.0 - vfreq * (range->vertical_blank + borders)))
            * (range->vertical_blank + borders)), 1);
   while ((vfreq * vvt < range->hfreq_min)
         && (vfreq * (vvt + 1) < range->hfreq_max))
      vvt++;
   return vvt;
}

static int get_line_params(video_modeline_t *mode,
      video_modeline_range_t *range, int char_size)
{
   int hhi, hhf, hht;
   int hh, hs, he, ht;
   double line_time, char_time, new_char_time;
   double hfront_porch_min, hsync_pulse_min, hback_porch_min;

   hfront_porch_min = range->hfront_porch * .90;
   hsync_pulse_min  = range->hsync_pulse  * .90;
   hback_porch_min  = range->hback_porch  * .90;

   line_time        = 1 / mode->hfreq * 1000000;

   hh               = mode->hactive / char_size;
   hs = he = ht     = 1;

   do
   {
      char_time = line_time / (hh + hs + he + ht);
      if (hs * char_time < hfront_porch_min ||
            fabs((hs + 1) * char_time - range->hfront_porch)
            < fabs(hs * char_time - range->hfront_porch))
         hs++;

      if (he * char_time < hsync_pulse_min ||
            fabs((he + 1) * char_time - range->hsync_pulse)
            < fabs(he * char_time - range->hsync_pulse))
         he++;

      if (ht * char_time < hback_porch_min ||
            fabs((ht + 1) * char_time - range->hback_porch)
            < fabs(ht * char_time - range->hback_porch))
         ht++;

      new_char_time = line_time / (hh + hs + he + ht);
   } while (new_char_time != char_time);

   hhi = (hh + hs) * char_size;
   hhf = (hh + hs + he) * char_size;
   hht = (hh + hs + he + ht) * char_size;

   mode->hbegin  = hhi;
   mode->hend    = hhf;
   mode->htotal  = hht;

   return 0;
}

int modeline_create(video_modeline_t *s_mode, video_modeline_t *t_mode,
      video_modeline_range_t *range, video_modeline_gen_t *cs)
{
   double vfreq_real     = 0;
   double interlace      = 1;
   double doublescan     = 1;
   double scan_factor    = 1;
   int x_scale           = 0;
   int y_scale           = 0;
   int v_scale           = 0;
   double x_fscale       = 0;
   double y_fscale       = 0;
   double v_fscale       = 0;
   double x_diff         = 0;
   double y_diff         = 0;
   double v_diff         = 0;
   double y_ratio        = 0;
   double borders        = 0;
   int rotation          = s_mode->type & MODELINE_ROTATED;
   double source_aspect  = rotation
      ? 1.0 / (MODELINE_STANDARD_CRT_ASPECT)
      : (MODELINE_STANDARD_CRT_ASPECT);
   t_mode->result.weight = 0;

   /* Vertical refresh: fit the vertical frequency into this range */
   v_scale = scale_into_range_d(t_mode->vfreq, range->vfreq_min,
         range->vfreq_max);

   if (!v_scale && (t_mode->type & MODELINE_V_FREQ_EDITABLE))
   {
      t_mode->vfreq = t_mode->vfreq < range->vfreq_min
         ? range->vfreq_min : range->vfreq_max;
      v_scale       = 1;
   }
   else if (v_scale != 1 && !(t_mode->type & MODELINE_V_FREQ_EDITABLE))
   {
      t_mode->result.weight |= MODELINE_R_OUT_OF_RANGE;
      return -1;
   }

   /* Vertical resolution: progressive range first */
   if (range->progressive_lines_min
         && (!t_mode->interlace || (t_mode->type & MODELINE_SCAN_EDITABLE)))
      y_scale = scale_into_range_i(t_mode->vactive,
            range->progressive_lines_min, range->progressive_lines_max);

   /* then the interlaced range, if any */
   if (!y_scale && range->interlaced_lines_min && cs->interlace
         && (t_mode->interlace || (t_mode->type & MODELINE_SCAN_EDITABLE)))
   {
      y_scale = scale_into_range_i(t_mode->vactive,
            range->interlaced_lines_min, range->interlaced_lines_max);
      interlace = 2;
   }

   /* integer scaling */
   if (y_scale == 1
         || (y_scale > 1 && (t_mode->type & MODELINE_Y_RES_EDITABLE)))
   {
      int y_source_scaled;

      if (cs->doublescan && y_scale % 2 == 0)
      {
         y_scale   /= 2;
         doublescan = 0.5;
      }
      scan_factor = interlace * doublescan;

      /* Top border for multi-standard consumer TVs */
      if (cs->v_shift_correct)
         borders = (range->progressive_lines_max
               - t_mode->vactive * y_scale / interlace)
            * (1.0 / range->hfreq_min) / 2;

      /* Expected achievable refresh for this height */
      vfreq_real = MODELINE_MIN(t_mode->vfreq * v_scale,
            max_vfreq_for_yres(t_mode->vactive * y_scale, range, borders,
               scan_factor));
      if (vfreq_real != t_mode->vfreq * v_scale
            && !(t_mode->type & MODELINE_V_FREQ_EDITABLE))
      {
         t_mode->result.weight |= MODELINE_R_OUT_OF_RANGE;
         return -1;
      }

      /* Ratio of the scaled height against the original height */
      y_ratio         = (double)t_mode->vactive * y_scale / s_mode->vactive;
      y_source_scaled = (int)(s_mode->vactive * floor(y_ratio));

      /* Original height does not fit the target: stretch */
      if (!y_source_scaled)
         t_mode->result.weight |= MODELINE_R_RES_STRETCH;
      else
      {
         /* LCD ranges are excluded from raw border computation */
         if ((t_mode->type & MODELINE_V_FREQ_EDITABLE)
               && range->progressive_lines_max - range->progressive_lines_min > 0)
         {
            /* Borders in physical lines rather than logical resolution */
            int tot_yres   = total_lines_for_yres(t_mode->vactive * y_scale,
                  vfreq_real, range, borders, scan_factor);
            int tot_source = total_lines_for_yres(y_source_scaled,
                  t_mode->vfreq * v_scale, range, borders, scan_factor);
            int y_min, tot_rest;
            y_diff = tot_yres > tot_source
               ? (double)(tot_yres % tot_source) / tot_yres * 100 : 0;

            /* Penalize the logical lines added to meet the lower limit */
            y_min    = interlace == 2
               ? range->interlaced_lines_min : range->progressive_lines_min;
            tot_rest = (y_min >= y_source_scaled / doublescan)
               ? y_min % (int)(y_source_scaled / doublescan) : 0;
            y_diff  += (double)tot_rest / tot_yres * 100;
         }
         else
            y_diff = (double)((t_mode->vactive * y_scale) % y_source_scaled)
               / (t_mode->vactive * y_scale) * 100;

         /* Integer ratio between source and target, used for prescaling */
         y_scale = (int)floor(y_ratio);

         /* Borders under 10%: integer scaling, else stretch */
         if (!(y_ratio >= 1.0 && y_ratio < 16.0 && y_diff < 10.0))
            t_mode->result.weight |= MODELINE_R_RES_STRETCH;
      }
   }
   /* fractional scaling allowed */
   else if (t_mode->type & MODELINE_Y_RES_EDITABLE)
      t_mode->result.weight |= MODELINE_R_RES_STRETCH;
   else
   {
      t_mode->result.weight |= MODELINE_R_OUT_OF_RANGE;
      return -1;
   }

   /* Horizontal resolution: the scaled case */
   if (!(t_mode->result.weight & MODELINE_R_RES_STRETCH))
   {
      if (t_mode->type & MODELINE_Y_RES_EDITABLE)
         t_mode->vactive *= y_scale;

      if (t_mode->type & MODELINE_X_RES_EDITABLE)
      {
         double aspect_corrector;
         x_scale          = cs->scale_proportional ? y_scale : 1;
         aspect_corrector = MODELINE_MAX(1.0,
               cs->monitor_aspect / source_aspect);
         t_mode->hactive  = modeline_normalize(
               (int)((double)t_mode->hactive * (double)x_scale
                  * aspect_corrector), cs->pixel_precision ? 1 : 8);
      }
      else
      {
         x_scale = t_mode->hactive / s_mode->hactive;
         if (x_scale)
         {
            x_scale = scale_into_aspect(s_mode->hactive, t_mode->hactive,
                  source_aspect, cs->monitor_aspect, &x_diff);
            if (x_diff > 15.0 && t_mode->hactive < cs->super_width)
               t_mode->result.weight |= MODELINE_R_RES_STRETCH;
         }
         else
            t_mode->result.weight |= MODELINE_R_RES_STRETCH;
      }
   }

   /* Fractional scaling in any of the previous steps */
   if (t_mode->result.weight & MODELINE_R_RES_STRETCH)
   {
      if (t_mode->type & MODELINE_Y_RES_EDITABLE)
      {
         /* The interlaced range first if it exists, for better resolution */
         t_mode->vactive = stretch_into_range(t_mode->vfreq * v_scale,
               range, borders, cs->interlace ? true : false, &interlace);

         vfreq_real = MODELINE_MIN(t_mode->vfreq * v_scale,
               max_vfreq_for_yres(t_mode->vactive, range, borders,
                  interlace));
      }

      if (t_mode->type & MODELINE_X_RES_EDITABLE)
         t_mode->hactive = MODELINE_MAX(t_mode->hactive,
               modeline_normalize(
                  (int)(MODELINE_STANDARD_CRT_ASPECT * t_mode->vactive),
                  cs->pixel_precision ? 1 : 8));

      x_scale = MODELINE_MAX(1, scale_into_aspect(s_mode->hactive,
               t_mode->hactive, source_aspect, cs->monitor_aspect, &x_diff));
      y_scale = MODELINE_MAX(1,
            (int)floor((double)t_mode->vactive / s_mode->vactive));

      scan_factor = interlace;
      doublescan  = 1;
   }

   x_fscale = (double)t_mode->hactive / s_mode->hactive
      * source_aspect / cs->monitor_aspect;
   y_fscale = (double)t_mode->vactive / s_mode->vactive;
   v_fscale = vfreq_real / s_mode->vfreq;
   v_diff   = (vfreq_real / v_scale) - s_mode->vfreq;
   if (fabs(v_diff) > cs->refresh_tolerance)
      t_mode->result.weight |= MODELINE_R_V_FREQ_OFF;

   /* Modeline generation */
   if (t_mode->type & MODELINE_V_FREQ_EDITABLE)
   {
      double margin         = 0;
      double vblank_lines   = 0;
      double vvt_ini        = 0;
      double v_front_porch;
      double interlace_incr = !cs->interlace_force_even && interlace == 2
         ? 0.5 : 0;
      int (*pf_round)(double);

      t_mode->vfreq = vfreq_real;

      vvt_ini       = total_lines_for_yres(t_mode->vactive, t_mode->vfreq,
            range, borders, scan_factor) + interlace_incr;

      t_mode->hfreq = t_mode->vfreq * vvt_ini;

horizontal_values:

      get_line_params(t_mode, range, cs->pixel_precision ? 1 : 8);

      t_mode->pclock = (uint64_t)(t_mode->htotal * t_mode->hfreq);
      if (t_mode->pclock <= cs->pclock_min)
      {
         if (t_mode->type & MODELINE_X_RES_EDITABLE)
         {
            x_scale         *= 2;
            x_fscale        *= 2;
            t_mode->hactive *= 2;
            goto horizontal_values;
         }
         t_mode->result.weight |= MODELINE_R_OUT_OF_RANGE;
         return -1;
      }

      /* Vertical blanking */
      t_mode->vtotal = (int)(vvt_ini * scan_factor);
      vblank_lines   = modeline_round_near(t_mode->hfreq
            * (range->vertical_blank + borders)) + interlace_incr;
      margin         = (t_mode->vtotal - t_mode->vactive
            - vblank_lines * scan_factor) / (cs->v_shift_correct ? 1 : 2);

      v_front_porch  = margin + t_mode->hfreq * range->vfront_porch
         * scan_factor + interlace_incr;
      pf_round       = interlace == 2
         ? (cs->interlace_force_even
               ? modeline_round_near_even : modeline_round_near_odd)
         : modeline_round_near;

      t_mode->vbegin = t_mode->vactive + MODELINE_MAX(pf_round(v_front_porch), 1);
      t_mode->vend   = t_mode->vbegin + MODELINE_MAX(modeline_round_near(
               t_mode->hfreq * range->vsync_pulse * scan_factor), 1);

      /* Final vfreq */
      t_mode->vfreq      = (t_mode->hfreq / t_mode->vtotal) * scan_factor;

      t_mode->hsync      = range->hsync_polarity;
      t_mode->vsync      = range->vsync_polarity;
      t_mode->interlace  = interlace == 2 ? 1 : 0;
      t_mode->doublescan = doublescan == 1 ? 0 : 1;
   }

   t_mode->result.scan_penalty = (s_mode->interlace != t_mode->interlace ? 1 : 0)
      + (s_mode->doublescan != t_mode->doublescan ? 1 : 0);
   t_mode->result.x_scale = ((t_mode->result.weight & MODELINE_R_RES_STRETCH)
         || t_mode->hactive >= cs->super_width) ? x_fscale : (double)x_scale;
   t_mode->result.y_scale = (t_mode->result.weight & MODELINE_R_RES_STRETCH)
      ? y_fscale : (double)y_scale;
   t_mode->result.v_scale = v_fscale;
   t_mode->result.x_diff  = x_diff;
   t_mode->result.y_diff  = y_diff;
   t_mode->result.v_diff  = v_diff;

   return 0;
}

/* Sum of two doubles rounded to a float with two decimals, the way
 * the scoring compares xy_diff: the float intermediate is part of
 * the tie-break behaviour. */
static double xy_diff_score(double x_diff, double y_diff)
{
   double v = (double)(float)((x_diff + y_diff) * 100);
   v        = v < 0.0 ? ceil(v - 0.5) : floor(v + 0.5);
   return (double)((float)v / 100.0f);
}

int modeline_compare(video_modeline_t *t, video_modeline_t *best)
{
   bool vector = (t->hactive == (int)t->result.x_scale);

   if (t->result.weight < best->result.weight)
      return 1;
   else if (t->result.weight <= best->result.weight)
   {
      double t_v_diff = fabs(t->result.v_diff);
      double b_v_diff = fabs(best->result.v_diff);

      if ((t->result.weight & MODELINE_R_RES_STRETCH) || vector)
      {
         double t_y_score = t->result.y_scale * (t->interlace ? (2.0 / 3.0) : 1.0);
         double b_y_score = best->result.y_scale * (best->interlace ? (2.0 / 3.0) : 1.0);

         if ((t_v_diff <  b_v_diff)
               || ((t_v_diff == b_v_diff) && (t_y_score > b_y_score))
               || ((t_v_diff == b_v_diff) && (t_y_score == b_y_score)
                  && (t->result.x_scale > best->result.x_scale)))
            return 1;
      }
      else
      {
         int t_y_score       = (int)(t->result.y_scale + t->result.scan_penalty);
         int b_y_score       = (int)(best->result.y_scale + best->result.scan_penalty);
         double xy_diff      = xy_diff_score(t->result.x_diff, t->result.y_diff);
         double best_xy_diff = xy_diff_score(best->result.x_diff, best->result.y_diff);

         if ((t_y_score < b_y_score)
               || ((t_y_score == b_y_score) && (xy_diff < best_xy_diff))
               || ((t_y_score == b_y_score) && (xy_diff == best_xy_diff)
                  && (t->result.x_scale < best->result.x_scale))
               || ((t_y_score == b_y_score) && (xy_diff == best_xy_diff)
                  && (t->result.x_scale == best->result.x_scale)
                  && (t_v_diff < b_v_diff)))
            return 1;
      }
   }
   return 0;
}

/* Based on the VESA GTF spreadsheet by Andy Morrish 1/5/97 */
int modeline_vesa_gtf(video_modeline_t *m)
{
   int C, M;
   int v_sync_lines, v_porch_lines_min, v_front_porch_lines;
   int v_back_porch_lines, v_sync_v_back_porch_lines, v_total_lines;
   int h_sync_width_percent, h_sync_width_pixels, h_blanking_pixels;
   int h_front_porch_pixels, h_total_pixels;
   double v_freq, v_freq_est, v_freq_real, v_sync_v_back_porch;
   double h_freq, h_period, h_period_real, h_ideal_blanking;
   double pixel_freq, interlace;

   /* Input vfreq is the field rate regardless of interlace */
   v_freq               = m->vfreq ? m->vfreq : (double)m->refresh;

   /* GTF defaults */
   v_sync_lines         = 3;
   v_porch_lines_min    = 1;
   v_front_porch_lines  = v_porch_lines_min;
   v_sync_v_back_porch  = 550;
   h_sync_width_percent = 8;
   M                    = (int)(128.0 / 256 * 600);
   C                    = (int)(((40 - 20) * 128.0 / 256) + 20);

   interlace            = m->interlace ? 0.5 : 0;
   h_period             = ((1.0 / v_freq) - (v_sync_v_back_porch / 1000000))
      / ((double)VIDEO_SCALE_H(m->dims) + v_front_porch_lines + interlace)
      * 1000000;
   v_sync_v_back_porch_lines = modeline_round_near(v_sync_v_back_porch / h_period);
   v_back_porch_lines   = v_sync_v_back_porch_lines - v_sync_lines;
   v_total_lines        = (int)VIDEO_SCALE_H(m->dims) + v_front_porch_lines
      + v_sync_lines
      + v_back_porch_lines;
   v_freq_est           = (1.0 / h_period) / v_total_lines * 1000000;
   h_period_real        = h_period / (v_freq / v_freq_est);
   v_freq_real          = (1.0 / h_period_real) / v_total_lines * 1000000;
   h_ideal_blanking     = (double)(C - (M * h_period_real / 1000));
   h_blanking_pixels    = modeline_round_near(
         (int)VIDEO_SCALE_W(m->dims) * h_ideal_blanking
         / (100 - h_ideal_blanking) / (2 * 8)) * (2 * 8);
   h_total_pixels       = (int)VIDEO_SCALE_W(m->dims) + h_blanking_pixels;
   pixel_freq           = h_total_pixels / h_period_real * 1000000;
   h_freq               = 1000000 / h_period_real;
   h_sync_width_pixels  = modeline_round_near(
         h_sync_width_percent * h_total_pixels / 100 / 8) * 8;
   h_front_porch_pixels = (h_blanking_pixels / 2) - h_sync_width_pixels;

   m->hactive = (int)VIDEO_SCALE_W(m->dims);
   m->hbegin  = m->hactive + h_front_porch_pixels;
   m->hend    = m->hbegin + h_sync_width_pixels;
   m->htotal  = h_total_pixels;
   m->vactive = (int)VIDEO_SCALE_H(m->dims);
   m->vbegin  = m->vactive + v_front_porch_lines;
   m->vend    = m->vbegin + v_sync_lines;
   m->vtotal  = v_total_lines;
   m->hfreq   = h_freq;
   m->vfreq   = v_freq_real;
   m->pclock  = (uint64_t)pixel_freq;
   m->hsync   = 0;
   m->vsync   = 1;

   return 1;
}

int modeline_parse(const char *user_modeline, video_modeline_t *mode)
{
   char txt[256];
   double pclock;
   int e;
   const char *quote_start, *quote_end;

   if (!strcmp(user_modeline, "auto"))
      return 0;

   /* Strip a quoted label */
   quote_start = strstr(user_modeline, "\"");
   if (quote_start)
   {
      quote_start++;
      quote_end = strstr(quote_start, "\"");
      if (!quote_end || *quote_end++ == 0)
         return 0;
      user_modeline = quote_end;
   }

   mode->interlace  = strstr(user_modeline, "interlace") ? 1 : 0;
   mode->doublescan = strstr(user_modeline, "doublescan") ? 1 : 0;
   mode->hsync      = strstr(user_modeline, "+hsync") ? 1 : 0;
   mode->vsync      = strstr(user_modeline, "+vsync") ? 1 : 0;

   e = sscanf(user_modeline, " %lf %d %d %d %d %d %d %d %d",
         &pclock,
         &mode->hactive, &mode->hbegin, &mode->hend, &mode->htotal,
         &mode->vactive, &mode->vbegin, &mode->vend, &mode->vtotal);

   if (e != 9)
   {
      RARCH_ERR("[Modeline] Missing parameter in user modeline: %s\n",
            user_modeline);
      memset(mode, 0, sizeof(*mode));
      return 0;
   }

   /* Both totals are divisors below */
   if (mode->htotal <= 0 || mode->vtotal <= 0)
   {
      RARCH_ERR("[Modeline] Zero total in user modeline: %s\n",
            user_modeline);
      memset(mode, 0, sizeof(*mode));
      return 0;
   }

   mode->pclock  = (uint64_t)(pclock * 1000000.0);
   /* Whole hertz: the line rate label is an integer division */
   mode->hfreq   = (double)(mode->pclock / (uint64_t)mode->htotal);
   mode->vfreq   = mode->hfreq / mode->vtotal * (mode->interlace ? 2 : 1);
   mode->refresh = (int)mode->vfreq;
   mode->dims    = VIDEO_SCALE_PACK(mode->hactive, mode->vactive);
   RARCH_DBG("[Modeline] User modeline %s\n",
         modeline_print(mode, txt, sizeof(txt), MODELINE_PRINT_FULL));

   return 1;
}

int modeline_to_monitor_range(video_modeline_range_t *range,
      video_modeline_t *mode)
{
   double line_time, pixel_time, interlace_factor;

   /* An empty vfreq range is created around the provided vfreq */
   if (range->vfreq_min == 0.0f)
      range->vfreq_min = mode->vfreq - 0.2;
   if (range->vfreq_max == 0.0f)
      range->vfreq_max = mode->vfreq + 0.2;

   if (mode->vfreq < range->vfreq_min || mode->vfreq > range->vfreq_max)
      return 0;

   line_time        = 1 / mode->hfreq;
   pixel_time       = line_time / mode->htotal * 1000000;
   interlace_factor = mode->interlace ? 0.5 : 1.0;

   range->hfront_porch = pixel_time * (mode->hbegin - mode->hactive);
   range->hsync_pulse  = pixel_time * (mode->hend - mode->hbegin);
   range->hback_porch  = pixel_time * (mode->htotal - mode->hend);

   /* The vertical fields are floored so the half line of interlaced
    * modes is not counted twice; the generator adds it back. */
   range->vfront_porch = line_time * floor((mode->vbegin - mode->vactive) * interlace_factor);
   range->vsync_pulse  = line_time * floor((mode->vend - mode->vbegin) * interlace_factor);
   range->vback_porch  = line_time * floor((mode->vtotal - mode->vend) * interlace_factor);
   range->vertical_blank = range->vfront_porch + range->vsync_pulse + range->vback_porch;

   range->hsync_polarity = mode->hsync;
   range->vsync_polarity = mode->vsync;

   range->progressive_lines_min = mode->interlace ? 0 : mode->vactive;
   range->progressive_lines_max = mode->interlace ? 0 : mode->vactive;
   range->interlaced_lines_min  = mode->interlace ? mode->vactive : 0;
   range->interlaced_lines_max  = mode->interlace ? mode->vactive : 0;

   range->hfreq_min = range->vfreq_min * mode->vtotal * interlace_factor;
   range->hfreq_max = range->vfreq_max * mode->vtotal * interlace_factor;

   return 1;
}

int modeline_adjust(video_modeline_t *mode, double hfreq_max,
      video_modeline_gen_t *cs)
{
   /* Out-of-range inputs are clamped and left in cs for the caller */

   /* H size, valid 0.5-2.0 */
   if (cs->h_size != 1.0f)
   {
      video_modeline_range_t range;

      if (cs->h_size > 2.0f)
         cs->h_size = 2.0f;
      else if (cs->h_size < 0.5f)
         cs->h_size = 0.5f;

      memset(&range, 0, sizeof(range));
      modeline_to_monitor_range(&range, mode);

      range.hfront_porch /= cs->h_size;
      range.hback_porch  /= cs->h_size;

      modeline_create(mode, mode, &range, cs);
   }

   /* H shift, positive or negative */
   if (cs->h_shift != 0)
   {
      if (cs->h_shift >= mode->hbegin - mode->hactive)
         cs->h_shift = mode->hbegin - mode->hactive - 1;
      else if (cs->h_shift <= mode->hend - mode->htotal)
         cs->h_shift = mode->hend - mode->htotal + 1;

      mode->hbegin -= cs->h_shift;
      mode->hend   -= cs->h_shift;
   }

   /* V shift, positive or negative */
   if (cs->v_shift != 0)
   {
      int vactive = mode->vactive;
      int vbegin  = mode->vbegin;
      int vend    = mode->vend;
      int vtotal  = mode->vtotal;
      int v_front_porch, v_back_porch, max_vtotal, border, padding;

      if (mode->interlace)
      {
         vactive >>= 1;
         vbegin  >>= 1;
         vend    >>= 1;
         vtotal  >>= 1;
      }

      v_front_porch = vbegin - vactive;
      v_back_porch  = vend - vtotal;
      max_vtotal    = (int)(hfreq_max / mode->vfreq);
      border        = max_vtotal - vtotal;
      padding       = 0;

      if (cs->v_shift >= v_front_porch)
      {
         int v_front_porch_ex = v_front_porch + border;
         if (cs->v_shift >= v_front_porch_ex)
            cs->v_shift = v_front_porch_ex - 1;

         padding = cs->v_shift - v_front_porch + 1;
         vbegin += padding;
         vend   += padding;
         vtotal += padding;
      }
      else if (cs->v_shift <= v_back_porch + 1)
      {
         int v_back_porch_ex = v_back_porch - border;
         if (cs->v_shift <= v_back_porch_ex + 1)
            cs->v_shift = v_back_porch_ex + 2;

         padding = -(cs->v_shift - v_back_porch - 2);
         vtotal += padding;
      }

      vbegin -= cs->v_shift;
      vend   -= cs->v_shift;

      if (mode->interlace)
      {
         vbegin = (vbegin << 1) | (mode->vbegin & 1);
         vend   = (vend << 1)   | (mode->vend & 1);
         vtotal = (vtotal << 1) | (mode->vtotal & 1);
      }

      mode->vbegin = vbegin;
      mode->vend   = vend;
      mode->vtotal = vtotal;

      if (padding != 0)
      {
         video_modeline_range_t range;
         mode->hfreq = mode->vfreq * mode->vtotal / (mode->interlace ? 2.0 : 1.0);

         memset(&range, 0, sizeof(range));
         modeline_to_monitor_range(&range, mode);
         modeline_monitor_show_range(&range);
         modeline_create(mode, mode, &range, cs);
      }
   }

   return 0;
}

int modeline_is_different(const video_modeline_t *n,
      const video_modeline_t *p)
{
   return n->pclock     != p->pclock
      ||  n->hactive    != p->hactive
      ||  n->hbegin     != p->hbegin
      ||  n->hend       != p->hend
      ||  n->htotal     != p->htotal
      ||  n->vactive    != p->vactive
      ||  n->vbegin     != p->vbegin
      ||  n->vend       != p->vend
      ||  n->vtotal     != p->vtotal
      ||  n->interlace  != p->interlace
      ||  n->doublescan != p->doublescan
      ||  n->hsync      != p->hsync
      ||  n->vsync      != p->vsync
      ||  n->csync      != p->csync;
}

void modeline_copy_timings(video_modeline_t *n, const video_modeline_t *p)
{
   n->pclock     = p->pclock;
   n->hactive    = p->hactive;
   n->hbegin     = p->hbegin;
   n->hend       = p->hend;
   n->htotal     = p->htotal;
   n->vactive    = p->vactive;
   n->vbegin     = p->vbegin;
   n->vend       = p->vend;
   n->vtotal     = p->vtotal;
   n->interlace  = p->interlace;
   n->doublescan = p->doublescan;
   n->hsync      = p->hsync;
   n->vsync      = p->vsync;
   n->csync      = p->csync;
   n->vfreq      = p->vfreq;
   n->hfreq      = p->hfreq;
}

char *modeline_print(const video_modeline_t *mode, char *s, size_t len,
      int flags)
{
   size_t _len = 0;
   s[0]        = '\0';

   if (flags & MODELINE_PRINT_LABEL)
      _len = (size_t)snprintf(s, len, "\"%dx%d_%d%s %.6fKHz %.6fHz\"",
            mode->hactive, mode->vactive, mode->refresh,
            mode->interlace ? "i" : "", mode->hfreq / 1000, mode->vfreq);

   if (flags & MODELINE_PRINT_LABEL_SDL)
      _len = (size_t)snprintf(s, len, "\"%dx%d_%.6f\"",
            mode->hactive, mode->vactive, mode->vfreq);

   if ((flags & MODELINE_PRINT_PARAMS) && _len < len)
      snprintf(s + _len, len - _len,
            " %.6f %d %d %d %d %d %d %d %d %s %s %s %s%s",
            (double)mode->pclock / 1000000.0,
            mode->hactive, mode->hbegin, mode->hend, mode->htotal,
            mode->vactive, mode->vbegin, mode->vend, mode->vtotal,
            mode->interlace ? "interlace" : "",
            mode->doublescan ? "doublescan" : "",
            mode->hsync ? "+hsync" : "-hsync",
            mode->vsync ? "+vsync" : "-vsync",
            mode->csync == MODELINE_CSYNC_NEGATIVE ? " CSync -CSync" :
            mode->csync == MODELINE_CSYNC_POSITIVE ? " CSync +CSync" : "");

   return s;
}

char *modeline_result(const video_modeline_t *mode, char *s, size_t len)
{
   if (mode->result.weight & MODELINE_R_OUT_OF_RANGE)
      snprintf(s, len, "rng(%d): out of range", mode->range);
   else
      snprintf(s, len,
            "rng(%d): %4d x%4d_%3.6f%s%s %3.6f [%s] scale(%.3f, %.3f, %.3f) diff(%.3f, %.3f, %.3f)",
            mode->range,
            mode->hactive, mode->vactive, mode->vfreq,
            mode->interlace ? "i" : "p", mode->doublescan ? "d" : "",
            mode->hfreq / 1000,
            (mode->result.weight & MODELINE_R_RES_STRETCH) ? "fract" : "integ",
            mode->result.x_scale, mode->result.y_scale, mode->result.v_scale,
            mode->result.x_diff, mode->result.y_diff, mode->result.v_diff);
   return s;
}

int modeline_round_near(double number)
{
   return (int)(number < 0.0 ? ceil(number - 0.5) : floor(number + 0.5));
}

int modeline_round_near_odd(double number)
{
   return (int)((int)ceil(number) % 2 == 0 ? floor(number) : ceil(number));
}

int modeline_round_near_even(double number)
{
   return (int)((int)ceil(number) % 2 == 1 ? floor(number) : ceil(number));
}

int modeline_normalize(int a, int b)
{
   int c = a % b;
   int d = a / b;
   if (c)
      d++;
   return d * b;
}

int modeline_real_res(int x)
{
   return (int)(x / 8) * 8;
}
#endif

#if !defined(MODELINE_ONLY) || defined(MODELINE_WITH_MONITOR)
#define HFREQ_MIN  14000
#define HFREQ_MAX  540672 /* 8192 * 1.1 * 60 */
#define VFREQ_MIN  40
#define VFREQ_MAX  200
#define PROGRESSIVE_LINES_MIN 128

int modeline_monitor_fill_range(video_modeline_range_t *range,
      const char *specs_line)
{
   video_modeline_range_t new_range;

   if (string_is_empty(specs_line))
      return 0;

   if (strcmp(specs_line, "auto"))
   {
      int e = sscanf(specs_line,
            "%lf-%lf,%lf-%lf,%lf,%lf,%lf,%lf,%lf,%lf,%d,%d,%d,%d,%d,%d",
            &new_range.hfreq_min, &new_range.hfreq_max,
            &new_range.vfreq_min, &new_range.vfreq_max,
            &new_range.hfront_porch, &new_range.hsync_pulse, &new_range.hback_porch,
            &new_range.vfront_porch, &new_range.vsync_pulse, &new_range.vback_porch,
            &new_range.hsync_polarity, &new_range.vsync_polarity,
            &new_range.progressive_lines_min, &new_range.progressive_lines_max,
            &new_range.interlaced_lines_min, &new_range.interlaced_lines_max);

      if (e != 16)
      {
         RARCH_ERR("[Modeline] Error trying to fill monitor range with: %s\n",
               specs_line);
         return -1;
      }

      new_range.vfront_porch   /= 1000;
      new_range.vsync_pulse    /= 1000;
      new_range.vback_porch    /= 1000;
      new_range.vertical_blank  = (new_range.vfront_porch
            + new_range.vsync_pulse + new_range.vback_porch);

      if (modeline_monitor_evaluate_range(&new_range))
      {
         RARCH_ERR("[Modeline] Error in monitor range (ignoring): %s\n",
               specs_line);
         return -1;
      }

      memcpy(range, &new_range, sizeof(*range));
      modeline_monitor_show_range(range);
   }
   return 0;
}

int modeline_monitor_fill_lcd_range(video_modeline_range_t *range,
      const char *specs_line)
{
   if (string_is_empty(specs_line))
      return 0;

   if (strcmp(specs_line, "auto"))
   {
      if (sscanf(specs_line, "%lf-%lf", &range->vfreq_min, &range->vfreq_max) == 2)
      {
         RARCH_DBG("[Modeline] LCD vfreq range set by user as %f-%f\n",
               range->vfreq_min, range->vfreq_max);
         return 1;
      }
      RARCH_ERR("[Modeline] Error trying to fill LCD range with: %s\n",
            specs_line);
   }
   /* Defaults */
   range->vfreq_min = 59;
   range->vfreq_max = 61;
   RARCH_DBG("[Modeline] Using default vfreq range for LCD %f-%f\n",
         range->vfreq_min, range->vfreq_max);

   return 0;
}

int modeline_monitor_show_range(video_modeline_range_t *range)
{
   RARCH_DBG("[Modeline] Monitor range %.2f-%.2f,%.2f-%.2f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%d,%d,%d,%d,%d\n",
         range->hfreq_min, range->hfreq_max,
         range->vfreq_min, range->vfreq_max,
         range->hfront_porch, range->hsync_pulse, range->hback_porch,
         range->vfront_porch * 1000, range->vsync_pulse * 1000, range->vback_porch * 1000,
         range->hsync_polarity, range->vsync_polarity,
         range->progressive_lines_min, range->progressive_lines_max,
         range->interlaced_lines_min, range->interlaced_lines_max);

   return 0;
}

int modeline_monitor_set_preset(const char *type,
      video_modeline_range_t *range)
{
   size_t i;

   for (i = 0; i < sizeof(modeline_presets) / sizeof(modeline_presets[0]); i++)
   {
      const modeline_preset_t *p = &modeline_presets[i];
      if (!strcmp(type, p->name) || (p->alias && !strcmp(type, p->alias)))
      {
         int n = 0;
         while (p->lines[n])
         {
            modeline_monitor_fill_range(&range[n], p->lines[n]);
            n++;
         }
         return n;
      }
   }

   /* VESA GTF */
   if (!strcmp(type, "vesa_480") || !strcmp(type, "vesa_600")
         || !strcmp(type, "vesa_768") || !strcmp(type, "vesa_1024"))
      return modeline_monitor_fill_vesa_gtf(&range[0], type);

   RARCH_ERR("[Modeline] Monitor type unknown: %s\n", type);
   return 0;
}

int modeline_monitor_fill_vesa_gtf(video_modeline_range_t *range,
      const char *max_lines)
{
   int lines = 0;
   int i     = 0;
   sscanf(max_lines, "vesa_%d", &lines);

   if (!lines)
      return 0;

   if (lines >= 480)
      i += modeline_monitor_fill_vesa_range(&range[i], 384, 480);
   if (lines >= 600)
      i += modeline_monitor_fill_vesa_range(&range[i], 480, 600);
   if (lines >= 768)
      i += modeline_monitor_fill_vesa_range(&range[i], 600, 768);
   if (lines >= 1024)
      i += modeline_monitor_fill_vesa_range(&range[i], 768, 1024);

   return i;
}

int modeline_monitor_fill_vesa_range(video_modeline_range_t *range,
      int lines_min, int lines_max)
{
   video_modeline_t mode;
   memset(&mode, 0, sizeof(mode));

   mode.dims        = VIDEO_SCALE_PACK(
         modeline_real_res((int)(MODELINE_STANDARD_CRT_ASPECT * lines_max)),
         lines_max);
   mode.refresh     = 60;
   range->vfreq_min = 50;
   range->vfreq_max = 65;

   modeline_vesa_gtf(&mode);
   modeline_to_monitor_range(range, &mode);

   range->progressive_lines_min = lines_min;
   range->hfreq_min             = mode.hfreq - 500;
   range->hfreq_max             = mode.hfreq + 500;
   modeline_monitor_show_range(range);

   return 1;
}

int modeline_monitor_evaluate_range(video_modeline_range_t *range)
{
   double line_time, frame_time;

   /* Frequency bands */
   if (range->hfreq_min < HFREQ_MIN || range->hfreq_min > HFREQ_MAX)
   {
      RARCH_ERR("[Modeline] hfreq_min %.2f out of range\n", range->hfreq_min);
      return 1;
   }
   if (range->hfreq_max < HFREQ_MIN || range->hfreq_max < range->hfreq_min
         || range->hfreq_max > HFREQ_MAX)
   {
      RARCH_ERR("[Modeline] hfreq_max %.2f out of range\n", range->hfreq_max);
      return 1;
   }
   if (range->vfreq_min < VFREQ_MIN || range->vfreq_min > VFREQ_MAX)
   {
      RARCH_ERR("[Modeline] vfreq_min %.2f out of range\n", range->vfreq_min);
      return 1;
   }
   if (range->vfreq_max < VFREQ_MIN || range->vfreq_max < range->vfreq_min
         || range->vfreq_max > VFREQ_MAX)
   {
      RARCH_ERR("[Modeline] vfreq_max %.2f out of range\n", range->vfreq_max);
      return 1;
   }

   /* No horizontal value may be longer than a whole line (us) */
   line_time = 1 / range->hfreq_max * 1000000;

   if (range->hfront_porch <= 0 || range->hfront_porch > line_time)
   {
      RARCH_ERR("[Modeline] hfront_porch %.3f out of range\n", range->hfront_porch);
      return 1;
   }
   if (range->hsync_pulse <= 0 || range->hsync_pulse > line_time)
   {
      RARCH_ERR("[Modeline] hsync_pulse %.3f out of range\n", range->hsync_pulse);
      return 1;
   }
   if (range->hback_porch <= 0 || range->hback_porch > line_time)
   {
      RARCH_ERR("[Modeline] hback_porch %.3f out of range\n", range->hback_porch);
      return 1;
   }

   /* No vertical value may be longer than a whole frame (ms) */
   frame_time = 1 / range->vfreq_max * 1000;

   if (range->vfront_porch <= 0 || range->vfront_porch > frame_time)
   {
      RARCH_ERR("[Modeline] vfront_porch %.3f out of range\n", range->vfront_porch);
      return 1;
   }
   if (range->vsync_pulse <= 0 || range->vsync_pulse > frame_time)
   {
      RARCH_ERR("[Modeline] vsync_pulse %.3f out of range\n", range->vsync_pulse);
      return 1;
   }
   if (range->vback_porch <= 0 || range->vback_porch > frame_time)
   {
      RARCH_ERR("[Modeline] vback_porch %.3f out of range\n", range->vback_porch);
      return 1;
   }

   /* Polarities */
   if (range->hsync_polarity != 0 && range->hsync_polarity != 1)
   {
      RARCH_ERR("[Modeline] Hsync polarity can be only 0 or 1\n");
      return 1;
   }
   if (range->vsync_polarity != 0 && range->vsync_polarity != 1)
   {
      RARCH_ERR("[Modeline] Vsync polarity can be only 0 or 1\n");
      return 1;
   }

   /* Progressive line limits */
   if (range->progressive_lines_min > 0
         && range->progressive_lines_min < PROGRESSIVE_LINES_MIN)
   {
      RARCH_ERR("[Modeline] progressive_lines_min must be greater than %d\n",
            PROGRESSIVE_LINES_MIN);
      return 1;
   }
   if ((range->progressive_lines_min + range->hfreq_max * range->vertical_blank)
         * range->vfreq_min > range->hfreq_max)
   {
      RARCH_ERR("[Modeline] progressive_lines_min %d out of range\n",
            range->progressive_lines_min);
      return 1;
   }
   if (range->progressive_lines_max < range->progressive_lines_min)
   {
      RARCH_ERR("[Modeline] progressive_lines_max must greater than progressive_lines_min\n");
      return 1;
   }
   if ((range->progressive_lines_max + range->hfreq_max * range->vertical_blank)
         * range->vfreq_min > range->hfreq_max)
   {
      RARCH_ERR("[Modeline] progressive_lines_max %d out of range\n",
            range->progressive_lines_max);
      return 1;
   }

   /* Interlaced line limits */
   if (range->interlaced_lines_min != 0)
   {
      if (range->interlaced_lines_min < range->progressive_lines_max)
      {
         RARCH_ERR("[Modeline] interlaced_lines_min must greater than progressive_lines_max\n");
         return 1;
      }
      if (range->interlaced_lines_min < PROGRESSIVE_LINES_MIN * 2)
      {
         RARCH_ERR("[Modeline] interlaced_lines_min must be greater than %d\n",
               PROGRESSIVE_LINES_MIN * 2);
         return 1;
      }
      if ((range->interlaced_lines_min / 2 + range->hfreq_max * range->vertical_blank)
            * range->vfreq_min > range->hfreq_max)
      {
         RARCH_ERR("[Modeline] interlaced_lines_min %d out of range\n",
               range->interlaced_lines_min);
         return 1;
      }
      if (range->interlaced_lines_max < range->interlaced_lines_min)
      {
         RARCH_ERR("[Modeline] interlaced_lines_max must greater than interlaced_lines_min\n");
         return 1;
      }
      if ((range->interlaced_lines_max / 2 + range->hfreq_max * range->vertical_blank)
            * range->vfreq_min > range->hfreq_max)
      {
         RARCH_ERR("[Modeline] interlaced_lines_max %d out of range\n",
               range->interlaced_lines_max);
         return 1;
      }
   }
   else if (range->interlaced_lines_max != 0)
   {
      RARCH_ERR("[Modeline] interlaced_lines_max must be zero if interlaced_lines_min is not defined\n");
      return 1;
   }
   return 0;
}
#endif

#if !defined(MODELINE_ONLY) || defined(MODELINE_WITH_LIST)
void modeline_log_mode(const video_modeline_ops_t *ops,
      const video_modeline_t *mode)
{
   char txt[256];
   RARCH_DBG("[Modeline] %s timing %s\n",
         (ops && ops->name) ? ops->name : "dummy",
         modeline_print(mode, txt, sizeof(txt), MODELINE_PRINT_FULL));
}

static void modeline_filter_modes(video_modeline_gen_t *gen)
{
   int i;
   unsigned caps = gen->caps;

   for (i = 0; i < gen->num_modes; i++)
   {
      video_modeline_t *mode = &gen->modes[i];

      if (gen->refresh_dont_care)
         mode->type |= MODELINE_V_FREQ_EDITABLE;

      if (caps & MODELINE_CAPS_UPDATE)
         mode->type |= MODELINE_V_FREQ_EDITABLE;

      if (caps & MODELINE_CAPS_SCAN_EDITABLE)
         mode->type |= MODELINE_SCAN_EDITABLE;

      if (!gen->modeline_generation)
         mode->type &= ~(MODELINE_XYV_EDITABLE | MODELINE_SCAN_EDITABLE);

      if ((mode->type & MODELINE_DESKTOP)
            && !(caps & MODELINE_CAPS_DESKTOP_EDITABLE))
         mode->type &= ~MODELINE_V_FREQ_EDITABLE;

      if (gen->lock_system_modes && (mode->type & MODELINE_TIMING_SYSTEM))
         mode->type |= MODELINE_DISABLED;

      /* The desktop mode stays unlocked as the fallback */
      if (mode->type & MODELINE_DESKTOP)
         mode->type &= ~MODELINE_DISABLED;

      /* Lock every mode that does not match the user's resolution rules */
      if (gen->user_mode.dims != 0 || gen->user_mode.refresh != 0)
      {
         unsigned user_w = VIDEO_SCALE_W(gen->user_mode.dims);
         unsigned user_h = VIDEO_SCALE_H(gen->user_mode.dims);
         if (!(   (VIDEO_SCALE_W(mode->dims) == user_w
                     || (mode->type & MODELINE_X_RES_EDITABLE)
                     || user_w == 0)
               && (VIDEO_SCALE_H(mode->dims) == user_h
                  || (mode->type & MODELINE_Y_RES_EDITABLE)
                  || user_h == 0)
               && (mode->refresh == gen->user_mode.refresh
                  || (mode->type & MODELINE_V_FREQ_EDITABLE)
                  || gen->user_mode.refresh == 0)))
            mode->type |= MODELINE_DISABLED;
         else
            mode->type &= ~MODELINE_DISABLED;
      }
   }
}

static void modeline_apply_user_mode(video_modeline_gen_t *gen,
      const video_modeline_t *mode)
{
   gen->user_mode = *mode;
   modeline_filter_modes(gen);
}

static double modeline_parse_aspect(const char *aspect)
{
   int num, den;
   if (sscanf(aspect, "%d:%d", &num, &den) == 2)
   {
      if (den == 0)
      {
         RARCH_ERR("[Modeline] Aspect denominator can't be zero\n");
         return MODELINE_STANDARD_CRT_ASPECT;
      }
      return ((double)num / (double)den);
   }

   RARCH_ERR("[Modeline] Aspect must be <num:den>\n");
   return MODELINE_STANDARD_CRT_ASPECT;
}

static void modeline_set_preset(video_modeline_gen_t *gen)
{
   int i;
   size_t len = strlen(gen->monitor);
   for (i = 0; i < (int)len; i++)
      gen->monitor[i] = (char)tolower((unsigned char)gen->monitor[i]);

   memset(gen->range, 0, sizeof(gen->range));

   if (!strcmp(gen->monitor, "custom"))
   {
      for (i = 0; i < MODELINE_MAX_RANGES; i++)
         modeline_monitor_fill_range(&gen->range[i], gen->crt_range[i]);
   }
   else if (!strcmp(gen->monitor, "lcd"))
      modeline_monitor_fill_lcd_range(&gen->range[0], gen->lcd_range);
   else if (!strcmp(gen->monitor, "edid"))
   {
      /* The display's own range limits; generic 15 kHz until the
       * consumer has read the block, or when it carries none */
      video_edid_info_t *info = gen->edid_len
         ? (video_edid_info_t*)calloc(1, sizeof(*info)) : NULL;
      int n = 0;
      if (info)
      {
         if (modeline_edid_parse(gen->edid, gen->edid_len, info))
            n = modeline_edid_fill_ranges(info, gen->range, MODELINE_MAX_RANGES);
         free(info);
      }
      if (n == 0)
      {
         if (gen->edid_len)
            RARCH_WARN("[Modeline] The display's EDID carries no usable range limits; using generic_15\n");
         modeline_monitor_set_preset("generic_15", gen->range);
      }
      else
         RARCH_LOG("[Modeline] %d range(s) from the display's EDID\n", n);
   }
   else if (modeline_monitor_set_preset(gen->monitor, gen->range) == 0)
      modeline_monitor_set_preset("generic_15", gen->range);
}

void modeline_set_monitor(video_modeline_gen_t *gen, const char *preset)
{
   strlcpy(gen->monitor, preset, sizeof(gen->monitor));
   modeline_set_preset(gen);
}

void modeline_set_user_mode(video_modeline_gen_t *gen, unsigned dims,
      int refresh)
{
   video_modeline_t user_mode;
   memset(&user_mode, 0, sizeof(user_mode));
   user_mode.dims    = dims;
   user_mode.refresh = refresh;
   modeline_apply_user_mode(gen, &user_mode);
}

video_modeline_gen_t *modeline_gen_new(void)
{
   int i;
   video_modeline_gen_t *gen = (video_modeline_gen_t*)calloc(1, sizeof(*gen));
   if (!gen)
      return NULL;

   gen->modes  = (video_modeline_t*)calloc(MODELINE_MAX_MODES, sizeof(*gen->modes));
   gen->backup = (video_modeline_t*)calloc(MODELINE_MAX_MODES, sizeof(*gen->backup));
   if (!gen->modes || !gen->backup)
   {
      modeline_gen_free(gen);
      return NULL;
   }

   /* Range lines carry decimals; parse them the same way on every locale */
   setlocale(LC_NUMERIC, "C");

   /* Display defaults */
   strlcpy(gen->monitor, "generic_15", sizeof(gen->monitor));
   strlcpy(gen->user_modeline, "auto", sizeof(gen->user_modeline));
   strlcpy(gen->lcd_range, "auto", sizeof(gen->lcd_range));
   for (i = 0; i < MODELINE_MAX_RANGES; i++)
      strlcpy(gen->crt_range[i], "auto", sizeof(gen->crt_range[i]));
   strlcpy(gen->disp.screen, "auto", sizeof(gen->disp.screen));
   strlcpy(gen->disp.custom_timing, "auto", sizeof(gen->disp.custom_timing));
   gen->csync                      = MODELINE_CSYNC_OFF;
   gen->modeline_generation         = true;
   gen->disp.lock_unsupported_modes = true;
   gen->lock_system_modes           = true;
   gen->refresh_dont_care           = false;

   /* Generator defaults */
   gen->interlace            = 1;
   gen->doublescan           = 1;
   gen->pclock_min           = 0;
   gen->monitor_aspect       = MODELINE_STANDARD_CRT_ASPECT;
   gen->refresh_tolerance    = 2.0;
   gen->super_width          = 2560;
   gen->h_shift              = 0;
   gen->v_shift              = 0;
   gen->h_size               = 1.0;
   gen->v_shift_correct      = 0;
   gen->pixel_precision      = 1;
   gen->interlace_force_even = 0;
   gen->scale_proportional   = 1;
   gen->caps                 = MODELINE_CAPS_ADD;

   modeline_set_preset(gen);
   return gen;
}

void modeline_gen_free(video_modeline_gen_t *gen)
{
   if (!gen)
      return;
   free(gen->modes);
   free(gen->backup);
   free(gen);
}

void modeline_set_option(video_modeline_gen_t *gen, const char *key,
      const char *value)
{
   if (!strcmp(key, "monitor"))
      modeline_set_monitor(gen, value);
   else if (!strncmp(key, "crt_range", 9) && key[9] >= '0' && key[9] <= '9'
         && key[10] == '\0')
      strlcpy(gen->crt_range[key[9] - '0'], value,
            sizeof(gen->crt_range[0]));
   else if (!strcmp(key, "lcd_range"))
      strlcpy(gen->lcd_range, value, sizeof(gen->lcd_range));
   else if (!strcmp(key, "modeline"))
      strlcpy(gen->user_modeline, value, sizeof(gen->user_modeline));
   else if (!strcmp(key, "user_mode"))
   {
      video_modeline_t user_mode;
      memset(&user_mode, 0, sizeof(user_mode));
      if (strcmp(value, "auto"))
      {
         int w = 0, h = 0;
         if (sscanf(value, "%dx%d@%d", &w, &h, &user_mode.refresh) < 1)
         {
            RARCH_ERR("[Modeline] user_mode must be <w>x<h>@<r>\n");
            return;
         }
         user_mode.dims = VIDEO_SCALE_PACK(w, h);
      }
      modeline_apply_user_mode(gen, &user_mode);
   }
   else if (!strcmp(key, "csync"))
   {
      if (!strcmp(value, "off"))
         gen->csync = MODELINE_CSYNC_OFF;
      else if (!strcmp(value, "negative"))
         gen->csync = MODELINE_CSYNC_NEGATIVE;
      else if (!strcmp(value, "positive"))
         gen->csync = MODELINE_CSYNC_POSITIVE;
      else
      {
         gen->csync = MODELINE_CSYNC_OFF;
         RARCH_ERR("[Modeline] Invalid csync '%s' (off|negative|positive), using off\n", value);
      }
   }
   /* Display options */
   else if (!strcmp(key, "display"))
      strlcpy(gen->disp.screen, value, sizeof(gen->disp.screen));
   else if (!strcmp(key, "api"))
      strlcpy(gen->disp.api, value, sizeof(gen->disp.api));
   else if (!strcmp(key, "modeline_generation"))
      gen->modeline_generation = atoi(value) ? true : false;
   else if (!strcmp(key, "lock_unsupported_modes"))
      gen->disp.lock_unsupported_modes = atoi(value) ? true : false;
   else if (!strcmp(key, "lock_system_modes"))
      gen->lock_system_modes = atoi(value) ? true : false;
   else if (!strcmp(key, "refresh_dont_care"))
      gen->refresh_dont_care = atoi(value) ? true : false;
   else if (!strcmp(key, "keep_changes"))
      gen->disp.keep_changes = atoi(value) ? true : false;
   /* Generator options */
   else if (!strcmp(key, "interlace"))
      gen->interlace = atoi(value);
   else if (!strcmp(key, "doublescan"))
      gen->doublescan = atoi(value);
   else if (!strcmp(key, "dotclock_min"))
   {
      double pclock_min = 0.0;
      sscanf(value, "%lf", &pclock_min);
      gen->pclock_min = (uint64_t)(pclock_min * 1000000);
   }
   else if (!strcmp(key, "sync_refresh_tolerance"))
   {
      double refresh_tolerance = 0.0;
      sscanf(value, "%lf", &refresh_tolerance);
      gen->refresh_tolerance = refresh_tolerance;
   }
   else if (!strcmp(key, "super_width"))
   {
      int super_width = 0;
      sscanf(value, "%d", &super_width);
      gen->super_width = super_width;
   }
   else if (!strcmp(key, "aspect"))
      gen->monitor_aspect = modeline_parse_aspect(value);
   else if (!strcmp(key, "h_size"))
   {
      double h_size = 1.0;
      sscanf(value, "%lf", &h_size);
      gen->h_size = h_size;
   }
   else if (!strcmp(key, "h_shift"))
   {
      int h_shift = 0;
      sscanf(value, "%d", &h_shift);
      gen->h_shift = h_shift;
   }
   else if (!strcmp(key, "v_shift"))
   {
      int v_shift = 0;
      sscanf(value, "%d", &v_shift);
      gen->v_shift = v_shift;
   }
   else if (!strcmp(key, "v_shift_correct"))
      gen->v_shift_correct = atoi(value);
   else if (!strcmp(key, "pixel_precision"))
      gen->pixel_precision = atoi(value);
   else if (!strcmp(key, "interlace_force_even"))
      gen->interlace_force_even = atoi(value);
   else if (!strcmp(key, "scale_proportional"))
      gen->scale_proportional = atoi(value);
   /* Backend options */
   else if (!strcmp(key, "screen_compositing"))
      gen->disp.screen_compositing = atoi(value) ? true : false;
   else if (!strcmp(key, "screen_reordering"))
      gen->disp.screen_reordering = atoi(value) ? true : false;
   else if (!strcmp(key, "allow_hardware_refresh"))
      gen->disp.allow_hardware_refresh = atoi(value) ? true : false;
   else if (!strcmp(key, "custom_timing"))
      strlcpy(gen->disp.custom_timing, value, sizeof(gen->disp.custom_timing));
   /* Logging goes through RetroArch's own verbosity */
   else if (!strcmp(key, "verbose") || !strcmp(key, "verbosity"))
      ;
   else
      RARCH_ERR("[Modeline] Invalid option %s\n", key);
}

void modeline_parse_options(video_modeline_gen_t *gen)
{
   video_modeline_t user_mode;

   RARCH_DBG("[Modeline] Display[%d] options: monitor[%s] generation[%s]\n",
         gen->index, gen->monitor, gen->modeline_generation ? "on" : "off");

   /* user_mode as <w>x<h>@<r> */
   modeline_apply_user_mode(gen, &gen->user_mode);

   /* A user modeline overrides user_mode */
   memset(&user_mode, 0, sizeof(user_mode));
   if (gen->modeline_generation)
   {
      if (modeline_parse(gen->user_modeline, &user_mode))
      {
         memset(gen->range, 0, sizeof(gen->range));
         user_mode.type |= MODELINE_USER_DEF;
         modeline_apply_user_mode(gen, &user_mode);
      }
   }

   /* Monitor specs */
   if (user_mode.hactive)
   {
      modeline_to_monitor_range(gen->range, &user_mode);
      modeline_monitor_show_range(gen->range);
   }
   else
      modeline_set_preset(gen);
}

/* LCD: derive the range from the desktop timing and pin the
 * resolution to the panel's native one. */
static bool modeline_auto_specs(video_modeline_gen_t *gen)
{
   video_modeline_t user_mode;

   if (     !VIDEO_SCALE_W(gen->desktop_mode.dims)
         || !VIDEO_SCALE_H(gen->desktop_mode.dims)
         || gen->desktop_mode.refresh == 0)
   {
      RARCH_ERR("[Modeline] Invalid desktop mode %ux%u@%d\n",
            VIDEO_SCALE_W(gen->desktop_mode.dims),
            VIDEO_SCALE_H(gen->desktop_mode.dims),
            gen->desktop_mode.refresh);
      return false;
   }

   RARCH_DBG("[Modeline] Creating automatic specs for LCD based on %s\n",
         (gen->desktop_mode.type & MODELINE_TIMING_SYSTEM)
         ? "VESA GTF" : "current timings");

   if (!strcmp(gen->lcd_range, "auto"))
   {
      snprintf(gen->lcd_range, sizeof(gen->lcd_range), "%d-%d",
            gen->desktop_mode.refresh - 1, gen->desktop_mode.refresh + 1);
      modeline_monitor_fill_lcd_range(gen->range, gen->lcd_range);
   }

   if (gen->desktop_mode.type & MODELINE_TIMING_SYSTEM)
      modeline_vesa_gtf(&gen->desktop_mode);
   modeline_to_monitor_range(gen->range, &gen->desktop_mode);
   modeline_monitor_show_range(gen->range);

   memset(&user_mode, 0, sizeof(user_mode));
   user_mode.dims    = gen->desktop_mode.dims;
   user_mode.refresh = gen->desktop_mode.refresh;
   modeline_apply_user_mode(gen, &user_mode);

   return true;
}

bool modeline_list_init(video_modeline_gen_t *gen,
      const video_modeline_ops_t *ops)
{
   int i;

   gen->caps       = (ops && ops->caps) ? ops->caps(ops->data) : MODELINE_CAPS_ADD;
   gen->num_modes  = 0;
   gen->num_backup = 0;
   gen->selected   = NULL;
   gen->current    = NULL;
   memset(&gen->desktop_mode, 0, sizeof(gen->desktop_mode));
   memset(gen->modes, 0, MODELINE_MAX_MODES * sizeof(*gen->modes));

   if (ops && ops->enum_modes)
   {
      int n = ops->enum_modes(ops->data, gen->modes, MODELINE_MAX_MODES);
      if (n < 0)
         return false;
      gen->num_modes = n;
   }

   for (i = 0; i < gen->num_modes; i++)
   {
      video_modeline_t *mode = &gen->modes[i];
      if (mode->type & MODELINE_DESKTOP)
      {
         gen->desktop_mode = *mode;
         if (!gen->current)
            gen->current = mode;
         if (mode->type & MODELINE_ROTATED)
            gen->desktop_is_rotated = true;
      }
      RARCH_DBG("[Modeline] [%3d] %4ux%4u @%3d%s%s %s: ", i + 1,
            VIDEO_SCALE_W(mode->dims), VIDEO_SCALE_H(mode->dims),
            mode->refresh,
            mode->interlace ? "i" : "p",
            (mode->type & MODELINE_DESKTOP) ? "*" : "",
            (mode->type & MODELINE_ROTATED) ? "rot" : "");
      modeline_log_mode(ops, mode);
   }

   memcpy(gen->backup, gen->modes, gen->num_modes * sizeof(*gen->modes));
   gen->num_backup = gen->num_modes;

   if (!strcmp(gen->monitor, "lcd"))
      modeline_auto_specs(gen);
   modeline_filter_modes(gen);

   return true;
}

video_modeline_t *modeline_find_id(video_modeline_gen_t *gen, int id)
{
   int i;
   for (i = 0; i < gen->num_modes; i++)
      if (gen->modes[i].id == id)
         return &gen->modes[i];
   return NULL;
}

video_modeline_t *modeline_get(video_modeline_gen_t *gen,
      const video_modeline_ops_t *ops, unsigned dims,
      double refresh, int flags)
{
   int width       = (int)VIDEO_SCALE_W(dims);
   int height      = (int)VIDEO_SCALE_H(dims);
   int i;
   video_modeline_t s_mode;
   video_modeline_t t_mode;
   video_modeline_t best_mode;
   char result[256];
   unsigned caps   = gen->caps;
   int csync       = (caps & MODELINE_CAPS_CSYNC)
      ? gen->csync : MODELINE_CSYNC_OFF;
   bool rotated    = (flags & MODELINE_REQ_ROTATED) ? true : false;
   bool interlaced = (flags & MODELINE_REQ_INTERLACED) ? true : false;
   bool dummy      = false;

   memset(&s_mode, 0, sizeof(s_mode));
   memset(&t_mode, 0, sizeof(t_mode));
   memset(&best_mode, 0, sizeof(best_mode));

   RARCH_LOG("[Modeline] Calculating best video mode for %dx%d@%.6f%s orientation: %s\n",
         width, height, refresh, interlaced ? "i" : "",
         rotated ? "rotated" : "normal");

   best_mode.result.weight |= MODELINE_R_OUT_OF_RANGE;
   gen->selected            = NULL;

   s_mode.interlace = interlaced;
   s_mode.vfreq     = refresh;
   s_mode.hactive   = width;
   s_mode.vactive   = height;

   if (rotated)
   {
      int tmp        = s_mode.hactive;
      s_mode.hactive = s_mode.vactive;
      s_mode.vactive = tmp;
      s_mode.type   |= MODELINE_ROTATED;
   }

   /* A full list makes room by dropping the oldest generated mode
    * that is not on the wire, so a long session keeps switching */
   if ((caps & MODELINE_CAPS_ADD) && gen->modeline_generation
         && gen->num_modes >= MODELINE_MAX_MODES)
   {
      for (i = gen->num_backup; i < gen->num_modes; i++)
      {
         if (&gen->modes[i] == gen->current)
            continue;
         gen->modes[i].type |= MODELINE_DELETE;
         modeline_flush(gen, ops);
         break;
      }
   }

   /* An editable slot for a new mode, when the backend can add one */
   if ((caps & MODELINE_CAPS_ADD) && gen->modeline_generation
         && gen->num_modes < MODELINE_MAX_MODES)
   {
      video_modeline_t *new_mode = &gen->modes[gen->num_modes];
      memset(new_mode, 0, sizeof(*new_mode));
      new_mode->type = MODELINE_XYV_EDITABLE | MODELINE_V_FREQ_EDITABLE
         | MODELINE_SCAN_EDITABLE | MODELINE_ADD
         | (gen->desktop_is_rotated ? MODELINE_ROTATED : MODELINE_OK);
      gen->num_modes++;
      dummy = true;
   }

   for (i = 0; i < gen->num_modes; i++)
   {
      int r;
      video_modeline_t *mode = &gen->modes[i];

      RARCH_DBG("[Modeline] %s%4u%sx%s%4u%s_%s%d=%.6fHz%s%s\n",
            (mode->type & MODELINE_X_RES_EDITABLE) ? "(" : "[",
            VIDEO_SCALE_W(mode->dims),
            (mode->type & MODELINE_X_RES_EDITABLE) ? ")" : "]",
            (mode->type & MODELINE_Y_RES_EDITABLE) ? "(" : "[",
            VIDEO_SCALE_H(mode->dims),
            (mode->type & MODELINE_Y_RES_EDITABLE) ? ")" : "]",
            (mode->type & MODELINE_V_FREQ_EDITABLE) ? "(" : "[", mode->refresh,
            mode->vfreq,
            (mode->type & MODELINE_V_FREQ_EDITABLE) ? ")" : "]",
            (mode->type & MODELINE_DISABLED) ? " - locked" : "");

      if (mode->type & MODELINE_DISABLED)
         continue;

      /* A CSync request takes only modes of its polarity; without
       * one, only the modes generated here are held to it */
      if (!(mode->type & MODELINE_ADD) && mode->csync != csync
            && (csync != MODELINE_CSYNC_OFF || i >= gen->num_backup))
         continue;

      for (r = 0; r < MODELINE_MAX_RANGES; r++)
      {
         if (gen->range[r].hfreq_min == 0)
            continue;

         t_mode = *mode;

         /* Editable fields start from the source or the user values */
         if (t_mode.type & MODELINE_X_RES_EDITABLE)
            t_mode.hactive = VIDEO_SCALE_W(gen->user_mode.dims)
               ? (int)VIDEO_SCALE_W(gen->user_mode.dims) : s_mode.hactive;

         if (t_mode.type & MODELINE_Y_RES_EDITABLE)
            t_mode.vactive = VIDEO_SCALE_H(gen->user_mode.dims)
               ? (int)VIDEO_SCALE_H(gen->user_mode.dims) : s_mode.vactive;

         if (t_mode.type & MODELINE_V_FREQ_EDITABLE)
         {
            /* A user vfreq means a user modeline: force it */
            if (gen->user_mode.vfreq)
               modeline_copy_timings(&t_mode, &gen->user_mode);
            else
               t_mode.vfreq = s_mode.vfreq;
         }

         if (VIDEO_SCALE_W(gen->user_mode.dims))
            t_mode.type &= ~MODELINE_X_RES_EDITABLE;
         if (VIDEO_SCALE_H(gen->user_mode.dims))
            t_mode.type &= ~MODELINE_Y_RES_EDITABLE;
         if (gen->user_mode.vfreq)
            t_mode.type &= ~MODELINE_V_FREQ_EDITABLE;

         modeline_create(&s_mode, &t_mode, &gen->range[r], gen);
         t_mode.csync = (t_mode.type & MODELINE_ADD) ? csync : mode->csync;
         t_mode.range = r;

         RARCH_DBG("[Modeline]   %s\n",
               modeline_result(&t_mode, result, sizeof(result)));

         if (modeline_compare(&t_mode, &best_mode))
         {
            best_mode     = t_mode;
            gen->selected = mode;
         }
      }
   }

   /* The slot goes back unless it won */
   if (dummy && gen->selected != &gen->modes[gen->num_modes - 1])
      gen->num_modes--;

   if (best_mode.result.weight & MODELINE_R_OUT_OF_RANGE)
   {
      gen->selected = NULL;
      RARCH_ERR("[Modeline] Could not find a video mode that meets your specs\n");
      return NULL;
   }

   if ((best_mode.type & MODELINE_V_FREQ_EDITABLE)
         && !(best_mode.result.weight & MODELINE_R_OUT_OF_RANGE))
      modeline_adjust(&best_mode, gen->range[best_mode.range].hfreq_max, gen);

   RARCH_DBG("[Modeline] %s (%dx%d@%.6f)->(%dx%d@%.6f)\n",
         rotated ? "rotated" : "normal",
         width, height, refresh, best_mode.hactive, best_mode.vactive,
         best_mode.vfreq);
   RARCH_DBG("[Modeline]   %s\n",
         modeline_result(&best_mode, result, sizeof(result)));

   if (gen->modeline_generation)
   {
      if (best_mode.type & MODELINE_ADD)
      {
         best_mode.dims    = VIDEO_SCALE_PACK(best_mode.hactive,
               best_mode.vactive);
         best_mode.refresh = (int)best_mode.vfreq;
         /* A new mode is locked once generated */
         best_mode.type   &= ~(MODELINE_X_RES_EDITABLE | MODELINE_Y_RES_EDITABLE);
      }
      else if (modeline_is_different(&best_mode, gen->selected) != 0)
         best_mode.type |= MODELINE_UPDATE;

      RARCH_LOG("[Modeline] Modeline %s\n",
            modeline_print(&best_mode, result, sizeof(result), MODELINE_PRINT_FULL));
   }

   gen->switching_required = (gen->current != gen->selected
         || (best_mode.type & MODELINE_UPDATE)) ? true : false;

   if (best_mode.id == 0)
      best_mode.id = ++gen->id_counter;

   *gen->selected = best_mode;
   return gen->selected;
}

bool modeline_flush(video_modeline_gen_t *gen,
      const video_modeline_ops_t *ops)
{
   int i;
   bool error   = false;
   bool pending = false;

   for (i = 0; i < gen->num_modes; i++)
   {
      bool ok                = true;
      video_modeline_t *mode = &gen->modes[i];

      if (!(mode->type & (MODELINE_UPDATE | MODELINE_ADD | MODELINE_DELETE)))
         continue;
      pending = true;

      if (mode->type & MODELINE_DELETE)
      {
         if (ops && ops->del)
            ok = ops->del(ops->data, mode);
      }
      else if (mode->type & MODELINE_ADD)
      {
         if (ops && ops->add)
            ok = ops->add(ops->data, mode);
      }
      else if (mode->type & MODELINE_UPDATE)
      {
         if (ops && ops->update)
            ok = ops->update(ops->data, mode);
      }

      if (ok)
         mode->type &= ~MODELINE_ERROR;
      else
      {
         mode->type |= MODELINE_ERROR;
         error       = true;
      }

      RARCH_DBG("[Modeline] %s %s mode ",
            (mode->type & MODELINE_ERROR) ? "error" : "success",
            (mode->type & MODELINE_DELETE) ? "deleting"
            : (mode->type & MODELINE_ADD) ? "adding" : "updating");
      modeline_log_mode(ops, mode);
   }

   if (pending && ops && ops->flush)
   {
      if (!ops->flush(ops->data))
         error = true;
   }

   /* Reflect the changes in the list */
   for (i = gen->num_modes; i-- > 0; )
   {
      video_modeline_t *mode = &gen->modes[i];

      if (mode->type & MODELINE_ERROR)
         continue;

      if (mode->type & MODELINE_DELETE)
      {
         /* The pointers into the list follow the compaction */
         if (gen->current == mode)
            gen->current = NULL;
         else if (gen->current > mode)
            gen->current--;
         if (gen->selected == mode)
            gen->selected = NULL;
         else if (gen->selected > mode)
            gen->selected--;
         if (i + 1 < gen->num_modes)
            memmove(&gen->modes[i], &gen->modes[i + 1],
                  (gen->num_modes - i - 1) * sizeof(*gen->modes));
         gen->num_modes--;
      }
      else
         mode->type &= ~(MODELINE_UPDATE | MODELINE_ADD);
   }

   return !error;
}

bool modeline_restore(video_modeline_gen_t *gen,
      const video_modeline_ops_t *ops)
{
   int i;

   for (i = gen->num_modes; i-- > 0; )
   {
      /* Added modes go; modified ones return to their enumerated timing */
      if (i + 1 > gen->num_backup)
         gen->modes[i].type |= MODELINE_DELETE;
      else if (modeline_is_different(&gen->modes[i], &gen->backup[i]))
      {
         gen->modes[i]       = gen->backup[i];
         gen->modes[i].type |= MODELINE_UPDATE;
      }
   }
   return modeline_flush(gen, ops);
}

bool modeline_set(video_modeline_gen_t *gen,
      const video_modeline_ops_t *ops, video_modeline_t *mode)
{
   if (!mode)
      return false;

   if (gen->switching_required || gen->current != mode)
   {
      if (!ops || !ops->set || !ops->set(ops->data, mode))
      {
         RARCH_ERR("[Modeline] Error switching to %dx%d@%f\n",
               mode->hactive, mode->vactive, mode->vfreq);
         return false;
      }
      gen->current = mode;
      RARCH_LOG("[Modeline] Switched to %dx%d@%f\n",
            mode->hactive, mode->vactive, mode->vfreq);
   }
   else
      RARCH_LOG("[Modeline] Switching not required\n");

   return true;
}
#endif

#if !defined(MODELINE_ONLY) || defined(MODELINE_WITH_INI)
#define MODELINE_INI_KEY_MAX   64
#define MODELINE_INI_VALUE_MAX 256

static bool modeline_ini_is_space(char c)
{
   return c == ' ' || c == '\n' || c == '\r' || c == '\t'
      || c == '\f' || c == '\v';
}

void modeline_ini_parse_buffer(video_modeline_gen_t *gen,
      const char *buf, size_t len)
{
   size_t pos = 0;
   char key[MODELINE_INI_KEY_MAX];
   char value[MODELINE_INI_VALUE_MAX];

   while (pos < len)
   {
      size_t start, end, key_end, klen, vlen;

      /* One line */
      start = pos;
      while (pos < len && buf[pos] != '\n')
         pos++;
      end = pos;
      if (pos < len)
         pos++;

      /* Trim both sides */
      while (start < end && modeline_ini_is_space(buf[start]))
         start++;
      while (end > start && modeline_ini_is_space(buf[end - 1]))
         end--;

      if (start == end || buf[start] == '#')
         continue;

      /* Key up to the first blank, value is the rest */
      key_end = start;
      while (key_end < end && !modeline_ini_is_space(buf[key_end]))
         key_end++;
      klen = key_end - start;
      if (klen == 0 || klen >= sizeof(key))
         continue;
      memcpy(key, buf + start, klen);
      key[klen] = '\0';

      while (key_end < end && modeline_ini_is_space(buf[key_end]))
         key_end++;
      vlen = end - key_end;
      if (vlen == 0)
         continue;
      if (vlen >= sizeof(value))
         vlen = sizeof(value) - 1;
      memcpy(value, buf + key_end, vlen);
      value[vlen] = '\0';

      modeline_set_option(gen, key, value);
   }
}

#ifdef MODELINE_STANDALONE
static bool modeline_ini_read(const char *path, char **buf, size_t *len)
{
   long size;
   FILE *f = fopen(path, "rb");
   if (!f)
      return false;
   fseek(f, 0, SEEK_END);
   size = ftell(f);
   fseek(f, 0, SEEK_SET);
   if (size < 0)
   {
      fclose(f);
      return false;
   }
   *buf = (char*)malloc((size_t)size + 1);
   if (!*buf)
   {
      fclose(f);
      return false;
   }
   *len = fread(*buf, 1, (size_t)size, f);
   (*buf)[*len] = '\0';
   fclose(f);
   return true;
}
#else
static bool modeline_ini_read(const char *path, char **buf, size_t *len)
{
   int64_t rlen = 0;
   if (!path_is_valid(path))
      return false;
   if (!filestream_read_file(path, (void**)buf, &rlen))
      return false;
   *len = (size_t)rlen;
   return true;
}
#endif

bool modeline_ini_load(video_modeline_gen_t *gen, const char *file_name)
{
   int i;
   char full_path[512];

   for (i = 0; modeline_ini_paths[i]; i++)
   {
      char *buf  = NULL;
      size_t len = 0;

      snprintf(full_path, sizeof(full_path), "%s%s",
            modeline_ini_paths[i], file_name);

      if (!modeline_ini_read(full_path, &buf, &len))
         continue;

      RARCH_DBG("[Modeline] Parsing %s\n", full_path);
      modeline_ini_parse_buffer(gen, buf, len);
      free(buf);
      return true;
   }
   return false;
}
#endif

#if !defined(MODELINE_ONLY) || defined(MODELINE_WITH_EDID)
/* Layout after the EDID 1.3 base block; the fixed bytes describe a
 * 48x36 cm analog RGB display with separate syncs and no established
 * or standard timings, so the only mode on offer is the detailed one. */
bool modeline_edid_build(const video_modeline_t *mode,
      const video_modeline_range_t *range, const char *name,
      uint8_t out[MODELINE_EDID_SIZE])
{
   int i;
   unsigned checksum;
   unsigned pclock_10k;
   int h_active, h_blank, h_offset, h_pulse;
   int v_active, v_blank, v_offset, v_pulse;
   static const uint8_t fixed_header[54] = {
      /* header */
      0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00,
      /* manufacturer "RAR", product, serial, week, year (2026) */
      0x48, 0x32, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 5, 2026 - 1990,
      /* EDID 1.3, analog input, 48x36 cm, gamma 2.2, features */
      1, 3, 0x6d, 48, 36, 120, 0x0a,
      /* chromaticity */
      0x5e, 0xc0, 0xa4, 0x59, 0x4a, 0x98, 0x25, 0x20, 0x50, 0x54,
      /* established timings: none */
      0x00, 0x00, 0x00,
      /* standard timings: none */
      0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
      0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01
   };

   if (!mode || !range || !out || mode->pclock == 0 || mode->htotal == 0)
      return false;

   memset(out, 0, MODELINE_EDID_SIZE);
   memcpy(out, fixed_header, sizeof(fixed_header));

   /* Detailed timing: the preferred mode */
   pclock_10k = (unsigned)(mode->pclock / 10000);
   h_active   = mode->hactive;
   h_blank    = mode->htotal - mode->hactive;
   h_offset   = mode->hbegin - mode->hactive;
   h_pulse    = mode->hend - mode->hbegin;
   v_active   = mode->vactive;
   v_blank    = mode->vtotal - mode->vactive;
   v_offset   = mode->vbegin - mode->vactive;
   v_pulse    = mode->vend - mode->vbegin;

   out[54] = pclock_10k & 0xff;
   out[55] = (pclock_10k >> 8) & 0xff;
   out[56] = h_active & 0xff;
   out[57] = h_blank & 0xff;
   out[58] = (((h_active >> 8) & 0x0f) << 4) | ((h_blank >> 8) & 0x0f);
   out[59] = v_active & 0xff;
   out[60] = v_blank & 0xff;
   out[61] = (((v_active >> 8) & 0x0f) << 4) | ((v_blank >> 8) & 0x0f);
   out[62] = h_offset & 0xff;
   out[63] = h_pulse & 0xff;
   out[64] = ((v_offset & 0x0f) << 4) | (v_pulse & 0x0f);
   out[65] = (((h_offset >> 8) & 0x03) << 6)
           | (((h_pulse >> 8) & 0x03) << 4)
           | (((v_offset >> 8) & 0x03) << 2)
           |  ((v_pulse >> 8) & 0x03);
   /* Image size 485x364 mm */
   out[66] = 485 & 0xff;
   out[67] = 364 & 0xff;
   out[68] = (((485 >> 8) & 0x0f) << 4) | ((364 >> 8) & 0x0f);
   out[69] = 0;
   out[70] = 0;
   /* Interlace, separate syncs (bits 4-3), vsync polarity bit 2,
    * hsync polarity bit 1 */
   out[71] = ((mode->interlace & 0x01) << 7) | 0x18
           | ((mode->vsync & 0x01) << 2) | ((mode->hsync & 0x01) << 1);

   /* Descriptor: serial number string */
   out[75] = 0xff;
   memcpy(out + 77, "RetroArch\n", 10);
   for (i = 87; i < 90; i++)
      out[i] = 0x20;

   /* Descriptor: monitor range limits, Hz and kHz */
   out[93]  = 0xfd;
   out[95]  = ((int)range->vfreq_min) & 0xff;
   out[96]  = ((int)range->vfreq_max) & 0xff;
   out[97]  = ((int)range->hfreq_min / 1000) & 0xff;
   out[98]  = ((int)range->hfreq_max / 1000) & 0xff;
   out[99]  = 0xff; /* max pixel clock: not specified */
   out[100] = 0;    /* no secondary GTF */
   out[101] = 0x0a;
   for (i = 102; i < 108; i++)
      out[i] = 0x20;

   /* Descriptor: monitor name, 13 characters, newline terminated */
   out[111] = 0xfc;
   for (i = 0; i < 13; i++)
   {
      char c = name ? name[i] : '\0';
      if (!c)
         break;
      out[113 + i] = (uint8_t)c;
   }
   if (i < 13)
      out[113 + i++] = 0x0a;
   for (; i < 13; i++)
      out[113 + i] = 0x20;

   /* No extension blocks; checksum makes the block sum to zero */
   out[126] = 0;
   checksum = 0;
   for (i = 0; i < 127; i++)
      checksum += out[i];
   out[127] = (uint8_t)((256 - (checksum & 0xff)) & 0xff);
   return true;
}

bool modeline_edid_for_gen(video_modeline_gen_t *gen,
      uint8_t out[MODELINE_EDID_SIZE])
{
   int i;
   video_modeline_t *mode;
   video_modeline_ops_t ops;

   if (!gen)
      return false;

   for (i = 0; i < MODELINE_MAX_RANGES; i++)
      if (gen->range[i].hfreq_min != 0)
         break;
   if (i == MODELINE_MAX_RANGES)
      return false;

   /* A generation-only list: the preset's 320x240@60 as a new mode */
   memset(&ops, 0, sizeof(ops));
   ops.name = "edid";
   modeline_list_init(gen, &ops);
   mode = modeline_get(gen, &ops, VIDEO_SCALE_PACK(320, 240), 60.0, 0);
   if (!mode)
      return false;
   return modeline_edid_build(mode, &gen->range[mode->range], gen->monitor, out);
}

/* ---- Reading ---- */

static bool edid_checksum_ok(const uint8_t *block)
{
   int i;
   unsigned sum = 0;
   for (i = 0; i < MODELINE_EDID_SIZE; i++)
      sum += block[i];
   return (sum & 0xff) == 0;
}

/* 18-byte detailed timing descriptor -> timing; false when the
 * descriptor is not a timing (pixel clock 0) */
static bool edid_parse_dtd(const uint8_t *d, uint8_t src,
      video_edid_timing_t *t)
{
   unsigned pclock_10k = d[0] | (d[1] << 8);
   if (pclock_10k == 0)
      return false;
   memset(t, 0, sizeof(*t));
   t->src       = src;
   t->pclock    = pclock_10k * 10000;
   t->hactive   = d[2] | ((d[4] & 0xf0) << 4);
   t->hblank    = d[3] | ((d[4] & 0x0f) << 8);
   t->vactive   = d[5] | ((d[7] & 0xf0) << 4);
   t->vblank    = d[6] | ((d[7] & 0x0f) << 8);
   t->hfront    = d[8]  | ((d[11] & 0xc0) << 2);
   t->hsync     = d[9]  | ((d[11] & 0x30) << 4);
   t->vfront    = (d[10] >> 4)  | ((d[11] & 0x0c) << 2);
   t->vsync     = (d[10] & 0x0f) | ((d[11] & 0x03) << 4);
   t->hsize_mm  = d[12] | ((d[14] & 0xf0) << 4);
   t->vsize_mm  = d[13] | ((d[14] & 0x0f) << 8);
   t->hborder   = d[15];
   t->vborder   = d[16];
   t->interlace = (d[17] & 0x80) != 0;
   t->stereo    = (d[17] >> 5) & 0x03;
   t->sync_type = (d[17] >> 3) & 0x03;
   /* Polarity bits only mean anything for separate syncs; analog
    * modes use bits 2-1 for serration and sync-on-green instead */
   if (t->sync_type == 3)
   {
      t->vsync_pos = (d[17] & 0x04) != 0;
      t->hsync_pos = (d[17] & 0x02) != 0;
   }
   return true;
}

/* DisplayID type I (v1.x, tag 0x03) and type VII (v2.0, tag 0x22)
 * share the 20-byte layout */
static bool edid_parse_did_timing(const uint8_t *d, video_edid_timing_t *t)
{
   unsigned pclock_10k = d[0] | (d[1] << 8) | (d[2] << 16);
   if (pclock_10k == 0)
      return false;
   memset(t, 0, sizeof(*t));
   t->src       = MODELINE_EDID_SRC_DISPLAYID;
   t->pclock    = (pclock_10k + 1) * 10000;
   t->preferred = (d[3] & 0x80) != 0;
   t->interlace = (d[3] & 0x10) != 0;
   t->stereo    = (d[3] >> 5) & 0x03;
   t->sync_type = 3;
   t->hactive   = (d[4]  | (d[5]  << 8)) + 1;
   t->hblank    = (d[6]  | (d[7]  << 8)) + 1;
   t->hfront    = (d[8]  | ((d[9]  & 0x7f) << 8)) + 1;
   t->hsync_pos = (d[9]  & 0x80) != 0;
   t->hsync     = (d[10] | (d[11] << 8)) + 1;
   t->vactive   = (d[12] | (d[13] << 8)) + 1;
   t->vblank    = (d[14] | (d[15] << 8)) + 1;
   t->vfront    = (d[16] | ((d[17] & 0x7f) << 8)) + 1;
   t->vsync_pos = (d[17] & 0x80) != 0;
   t->vsync     = (d[18] | (d[19] << 8)) + 1;
   return true;
}

static void edid_add_timing(video_edid_info_t *info,
      const video_edid_timing_t *t)
{
   if (info->n_timings < MODELINE_EDID_MAX_TIMINGS)
      info->timing[info->n_timings++] = *t;
}

static void edid_copy_text(char *out, const uint8_t *d)
{
   int i;
   for (i = 0; i < 13; i++)
   {
      if (d[i] == 0x0a || d[i] == 0)
         break;
      /* the spec pads with spaces and forbids control characters */
      out[i] = (d[i] < 0x20 || d[i] > 0x7e) ? ' ' : (char)d[i];
   }
   while (i > 0 && out[i - 1] == ' ')
      i--;
   out[i] = '\0';
}

static void edid_add_std(video_edid_info_t *info, uint8_t b1, uint8_t b2,
      bool pre13)
{
   video_edid_std_timing_t *s;
   unsigned w, h;
   if ((b1 == 0x01 && b2 == 0x01) || b1 == 0
         || info->n_std >= MODELINE_EDID_MAX_STD)
      return;
   s  = &info->std[info->n_std];
   w  = (b1 + 31) * 8;
   s->refresh = (b2 & 0x3f) + 60;
   switch (b2 >> 6)
   {
      case 0:  h = pre13 ? w : w * 10 / 16; break;
      case 1:  h = w * 3 / 4;  break;
      case 2:  h = w * 4 / 5;  break;
      default: h = w * 9 / 16; break;
   }
   s->dims    = VIDEO_SCALE_PACK(w, h);
   info->n_std++;
}

static void edid_parse_descriptor(video_edid_info_t *info,
      const uint8_t *d, bool pre13)
{
   video_edid_timing_t t;
   int i;

   if (d[0] != 0 || d[1] != 0 || d[2] != 0)
   {
      if (edid_parse_dtd(d, MODELINE_EDID_SRC_BASE, &t))
         edid_add_timing(info, &t);
      return;
   }

   switch (d[3])
   {
      case 0xff:
         edid_copy_text(info->serial_text, d + 5);
         break;
      case 0xfe:
         if (!info->text[0])
            edid_copy_text(info->text, d + 5);
         break;
      case 0xfc:
         edid_copy_text(info->name, d + 5);
         break;
      case 0xfd:
         info->has_range   = true;
         info->vfreq_min   = d[5];
         info->vfreq_max   = d[6];
         info->hfreq_min   = d[7];
         info->hfreq_max   = d[8];
         /* 1.4: byte 4 flags add 255 to the max, or to both */
         if (!pre13)
         {
            if (d[4] & 0x02) info->vfreq_max += 255;
            if (d[4] & 0x01) { info->vfreq_min += 255; info->vfreq_max += 255; }
            if (d[4] & 0x08) info->hfreq_max += 255;
            if (d[4] & 0x04) { info->hfreq_min += 255; info->hfreq_max += 255; }
         }
         info->pclock_max = (d[9] == 0xff) ? 0 : d[9] * 10;
         info->range_type = d[10];
         break;
      case 0xfa:
         for (i = 0; i < 6; i++)
            edid_add_std(info, d[5 + i * 2], d[6 + i * 2], pre13);
         break;
      default:
         break;
   }
}

static void edid_parse_cta(video_edid_ext_t *e, const uint8_t *b,
      video_edid_info_t *info)
{
   unsigned pos, dtd_off, end;
   video_edid_timing_t t;

   e->revision = b[1];
   dtd_off     = b[2];
   if (e->revision >= 2)
   {
      e->underscan   = (b[3] & 0x80) != 0;
      e->basic_audio = (b[3] & 0x40) != 0;
      e->ycbcr444    = (b[3] & 0x20) != 0;
      e->ycbcr422    = (b[3] & 0x10) != 0;
      e->native_dtds = b[3] & 0x0f;
   }

   /* Data block collection, revision 3 and up */
   end = dtd_off;
   if (end > MODELINE_EDID_SIZE - 1)
      end = MODELINE_EDID_SIZE - 1;
   pos = 4;
   while (e->revision >= 3 && dtd_off >= 4 && pos + 1 <= end)
   {
      unsigned tag = b[pos] >> 5;
      unsigned n   = b[pos] & 0x1f;
      const uint8_t *p = b + pos + 1;
      unsigned i;
      if (pos + 1 + n > end)
         break;
      switch (tag)
      {
         case 1:
            e->n_audio += n / 3;
            break;
         case 2:
            for (i = 0; i < n && e->n_vics < MODELINE_EDID_MAX_VICS; i++)
               e->vic[e->n_vics++] = p[i];
            break;
         case 3:
            if (n >= 5 && p[0] == 0x03 && p[1] == 0x0c && p[2] == 0x00)
            {
               e->hdmi         = true;
               e->hdmi_phys[0] = p[3];
               e->hdmi_phys[1] = p[4];
               if (n >= 7)
                  e->hdmi_max_tmds = p[6] * 5;
            }
            else if (n >= 5 && p[0] == 0xd8 && p[1] == 0x5d && p[2] == 0xc4)
            {
               e->hdmi_forum  = true;
               e->hf_max_tmds = p[4] * 5;
            }
            break;
         case 7:
            if (n >= 1)
            {
               switch (p[0])
               {
                  case 0x05:
                     e->colorimetry = true;
                     if (n >= 2)
                        e->colorimetry_flags = p[1];
                     break;
                  case 0x06:
                     e->hdr = true;
                     if (n >= 2) e->hdr_eotf    = p[1];
                     if (n >= 4) e->hdr_max_lum = p[3];
                     if (n >= 5) e->hdr_max_fal = p[4];
                     if (n >= 6) e->hdr_min_lum = p[5];
                     break;
                  case 0x0e:
                  case 0x0f:
                     e->ycbcr420 = true;
                     break;
                  default:
                     break;
               }
            }
            break;
         default:
            break;
      }
      pos += 1 + n;
   }

   /* Detailed timings from dtd_off to the checksum */
   if (dtd_off >= 4)
   {
      pos = dtd_off;
      while (pos + 18 <= MODELINE_EDID_SIZE - 1)
      {
         if (!edid_parse_dtd(b + pos, MODELINE_EDID_SRC_CTA, &t))
            break;
         edid_add_timing(info, &t);
         pos += 18;
      }
   }
}

static void edid_parse_displayid(video_edid_ext_t *e, const uint8_t *b,
      video_edid_info_t *info)
{
   unsigned pos, end;
   video_edid_timing_t t;
   /* byte 1: DisplayID version, byte 2: bytes in the section, byte 3:
    * product type, byte 4: extension count; sections follow */
   e->revision    = b[1];
   e->did_product = b[3];
   end            = 5 + b[2];
   if (end > MODELINE_EDID_SIZE - 1)
      end = MODELINE_EDID_SIZE - 1;
   pos = 5;
   while (pos + 3 <= end)
   {
      uint8_t  tag = b[pos];
      unsigned n   = b[pos + 2];
      unsigned i;
      bool timing_block;
      if (pos + 3 + n > end)
         break;
      if (e->n_sections < MODELINE_EDID_MAX_SECTIONS)
         e->section[e->n_sections++] = tag;
      timing_block = (e->revision >= 0x20) ? (tag == 0x22) : (tag == 0x03);
      if (timing_block)
         for (i = 0; i + 20 <= n; i += 20)
            if (edid_parse_did_timing(b + pos + 3 + i, &t))
               edid_add_timing(info, &t);
      pos += 3 + n;
   }
}

bool modeline_edid_parse(const uint8_t *data, size_t len,
      video_edid_info_t *info)
{
   static const uint8_t header[8] =
      { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
   int i;
   bool pre13;
   unsigned mfr;

   if (!info)
      return false;
   memset(info, 0, sizeof(*info));
   if (!data || len < MODELINE_EDID_SIZE)
      return false;
   if (len > MODELINE_EDID_MAX_LEN)
      len = MODELINE_EDID_MAX_LEN;

   info->len         = len;
   info->n_blocks    = (uint8_t)(len / MODELINE_EDID_SIZE);
   info->header_ok   = memcmp(data, header, 8) == 0;
   if (!info->header_ok)
      return false;
   info->checksum_ok = edid_checksum_ok(data);

   /* Vendor and product */
   mfr = (data[8] << 8) | data[9];
   info->manufacturer[0] = (char)('A' - 1 + ((mfr >> 10) & 0x1f));
   info->manufacturer[1] = (char)('A' - 1 + ((mfr >>  5) & 0x1f));
   info->manufacturer[2] = (char)('A' - 1 + ( mfr        & 0x1f));
   info->manufacturer[3] = '\0';
   for (i = 0; i < 3; i++)
      if (info->manufacturer[i] < 'A' || info->manufacturer[i] > 'Z')
         info->manufacturer[i] = '?';
   info->product   = data[10] | (data[11] << 8);
   info->serial    = data[12] | (data[13] << 8) | (data[14] << 16)
                   | ((uint32_t)data[15] << 24);
   info->ver_major = data[18];
   info->ver_minor = data[19];
   pre13           = (info->ver_major == 1 && info->ver_minor < 3);
   info->week      = data[16];
   if (data[17] != 0)
      info->year   = 1990 + data[17];
   /* 1.4: week 0xff makes byte 17 a model year; 1.3 reserves it */
   if (info->week == 0xff)
   {
      info->model_year = !pre13 && info->ver_minor >= 4;
      info->week       = 0;
   }
   else if (info->week > 54)
      info->week = 0;

   /* Video input */
   info->digital = (data[20] & 0x80) != 0;
   if (info->digital)
   {
      if (info->ver_major == 1 && info->ver_minor >= 4)
      {
         unsigned bpc = (data[20] >> 4) & 0x07;
         info->bit_depth = (bpc >= 1 && bpc <= 6) ? (uint8_t)(4 + bpc * 2) : 0;
         info->edid_interface = data[20] & 0x0f;
      }
      else
         info->dfp1x = (data[20] & 0x01) != 0;
   }
   else
   {
      info->analog_level = (data[20] >> 5) & 0x03;
      info->analog_sync  = data[20] & 0x1f;
   }

   info->width_cm   = data[21];
   info->height_cm  = data[22];
   info->gamma_x100 = (data[23] == 0xff) ? 0 : 100 + data[23];
   info->features   = data[24];

   /* Chromaticity, 10 bits each, in thousandths */
   info->red_x   = (((data[27] << 2) | ((data[25] >> 6) & 3)) * 1000 + 512) >> 10;
   info->red_y   = (((data[28] << 2) | ((data[25] >> 4) & 3)) * 1000 + 512) >> 10;
   info->green_x = (((data[29] << 2) | ((data[25] >> 2) & 3)) * 1000 + 512) >> 10;
   info->green_y = (((data[30] << 2) | ( data[25]       & 3)) * 1000 + 512) >> 10;
   info->blue_x  = (((data[31] << 2) | ((data[26] >> 6) & 3)) * 1000 + 512) >> 10;
   info->blue_y  = (((data[32] << 2) | ((data[26] >> 4) & 3)) * 1000 + 512) >> 10;
   info->white_x = (((data[33] << 2) | ((data[26] >> 2) & 3)) * 1000 + 512) >> 10;
   info->white_y = (((data[34] << 2) | ( data[26]       & 3)) * 1000 + 512) >> 10;

   /* Established timings: byte 35 bit 7 = 720x400@70 ... byte 37
    * bit 7 = 1152x870@75; kept in that reading order */
   info->established = 0;
   for (i = 0; i < 8; i++)
   {
      if (data[35] & (0x80 >> i)) info->established |= 1u << i;
      if (data[36] & (0x80 >> i)) info->established |= 1u << (8 + i);
   }
   if (data[37] & 0x80)
      info->established |= 1u << 16;
   info->est_mfr = data[37] & 0x7f;

   for (i = 0; i < 8; i++)
      edid_add_std(info, data[38 + i * 2], data[39 + i * 2], pre13);

   /* Descriptors; the first is the preferred timing when the feature
    * bit says so (always, from 1.3 on) */
   for (i = 0; i < 4; i++)
   {
      uint8_t before = info->n_timings;
      edid_parse_descriptor(info, data + 54 + i * 18, pre13);
      if (i == 0 && info->n_timings > before
            && (!pre13 || (info->features & 0x02)))
         info->timing[0].preferred = true;
   }

   /* Extensions */
   info->n_ext_declared = data[126];
   info->truncated      = (info->n_blocks < 1u + info->n_ext_declared);
   for (i = 1; i < (int)info->n_blocks && i <= 1 + (int)info->n_ext_declared
         && info->n_ext < MODELINE_EDID_MAX_BLOCKS - 1; i++)
   {
      const uint8_t *b   = data + i * MODELINE_EDID_SIZE;
      video_edid_ext_t *e = &info->ext[info->n_ext++];
      e->tag         = b[0];
      e->checksum_ok = edid_checksum_ok(b);
      switch (e->tag)
      {
         case MODELINE_EDID_EXT_CTA:
            edid_parse_cta(e, b, info);
            break;
         case MODELINE_EDID_EXT_DISPLAYID:
            edid_parse_displayid(e, b, info);
            break;
         default:
            e->revision = b[1];
            break;
      }
   }
   return true;
}

/* ---- Formatting ---- */

size_t modeline_edid_timing_str(const video_edid_timing_t *t,
      char *s, size_t len)
{
   double htotal, vtotal, hfreq, vfreq;
   if (!t || !s || !len)
      return 0;
   htotal = (double)(t->hactive + t->hblank);
   vtotal = (double)(t->vactive + t->vblank);
   hfreq  = htotal > 0 ? (double)t->pclock / htotal : 0.0;
   vfreq  = vtotal > 0 ? hfreq / vtotal * (t->interlace ? 2.0 : 1.0) : 0.0;
   return (size_t)snprintf(s, len, "%ux%u%c %.2f Hz, %.2f MHz, %.2f kHz",
         t->hactive, t->vactive, t->interlace ? 'i' : 'p',
         vfreq, (double)t->pclock / 1000000.0, hfreq / 1000.0);
}

size_t modeline_edid_modeline_str(const video_edid_timing_t *t,
      char *s, size_t len)
{
   if (!t || !s || !len)
      return 0;
   return (size_t)snprintf(s, len,
         "Modeline \"%ux%u\" %.3f %u %u %u %u %u %u %u %u %chsync %cvsync%s",
         t->hactive, t->vactive, (double)t->pclock / 1000000.0,
         t->hactive, t->hactive + t->hfront,
         t->hactive + t->hfront + t->hsync, t->hactive + t->hblank,
         t->vactive, t->vactive + t->vfront,
         t->vactive + t->vfront + t->vsync, t->vactive + t->vblank,
         t->hsync_pos ? '+' : '-', t->vsync_pos ? '+' : '-',
         t->interlace ? " interlace" : "");
}

/* The area a set of primaries encloses in the xy plane */
static double edid_gamut_area(const double *p)
{
   return fabs((p[2] - p[0]) * (p[5] - p[1])
             - (p[4] - p[0]) * (p[3] - p[1])) / 2.0;
}

size_t modeline_edid_gamut_str(const video_edid_info_t *info,
      char *s, size_t len)
{
   /* The standards a display's primaries are likely to sit on, red,
    * green then blue. sRGB and BT.709 share theirs, as do DCI-P3 and
    * Display P3 - the difference there is the white point, so the
    * two are told apart by that. */
   static const struct
   {
      const char *name;
      double p[6];
      /* Only where two standards share primaries and the white point
       * is what separates them; 0 elsewhere, so a panel calibrated to
       * another white still gets its primaries named. */
      double white_x, white_y;
   } gamuts[] = {
      { "sRGB / BT.709",  { 0.640, 0.330, 0.300, 0.600, 0.150, 0.060 }, 0.0, 0.0 },
      { "Display P3",     { 0.680, 0.320, 0.265, 0.690, 0.150, 0.060 }, 0.3127, 0.3290 },
      { "DCI-P3",         { 0.680, 0.320, 0.265, 0.690, 0.150, 0.060 }, 0.3140, 0.3510 },
      { "Adobe RGB",      { 0.640, 0.330, 0.210, 0.710, 0.150, 0.060 }, 0.0, 0.0 },
      { "BT.2020",        { 0.708, 0.292, 0.170, 0.797, 0.131, 0.046 }, 0.0, 0.0 },
      { "BT.601 (SMPTE C)", { 0.630, 0.340, 0.310, 0.595, 0.155, 0.070 }, 0.0, 0.0 }
   };
   static const struct
   {
      const char *name;
      double x, y;
   } whites[] = {
      { "D65", 0.3127, 0.3290 },
      { "D50", 0.3457, 0.3585 },
      { "DCI", 0.3140, 0.3510 },
      { "D75", 0.2990, 0.3150 },
      { "D93", 0.2831, 0.2971 }
   };
   static const double srgb[6] =
      { 0.640, 0.330, 0.300, 0.600, 0.150, 0.060 };
   double p[6], wx, wy, best = 0.0, area;
   const char *gamut = NULL;
   const char *white = NULL;
   size_t _len;
   int i;

   if (!info || !s || !len)
      return 0;
   if (!info->red_x && !info->green_x && !info->blue_x && !info->white_x)
      return 0;

   p[0] = info->red_x   / 1000.0; p[1] = info->red_y   / 1000.0;
   p[2] = info->green_x / 1000.0; p[3] = info->green_y / 1000.0;
   p[4] = info->blue_x  / 1000.0; p[5] = info->blue_y  / 1000.0;
   wx   = info->white_x / 1000.0; wy   = info->white_y / 1000.0;

   /* A standard's name only when every primary lands on it. EDID
    * stores each coordinate in ten bits, about a thousandth, and
    * panels are binned rather than exact, so the window is 0.015 -
    * wide enough for a real display, far too tight to confuse the
    * gamuts above with each other. */
   for (i = 0; i < (int)(sizeof(gamuts) / sizeof(gamuts[0])); i++)
   {
      double worst = 0.0;
      int j;
      for (j = 0; j < 6; j++)
      {
         double d = p[j] - gamuts[i].p[j];
         if (d < 0.0)
            d = -d;
         if (d > worst)
            worst = d;
      }
      if (worst > 0.015)
         continue;
      /* Same primaries, different white: DCI-P3 against Display P3.
       * Everything else takes its name from the primaries alone. */
      if (gamuts[i].white_x && (wx || wy))
      {
         double dw = fabs(wx - gamuts[i].white_x) + fabs(wy - gamuts[i].white_y);
         if (dw > 0.010)
            continue;
      }
      gamut = gamuts[i].name;
      break;
   }

   for (i = 0; i < (int)(sizeof(whites) / sizeof(whites[0])); i++)
   {
      double dw = fabs(wx - whites[i].x) + fabs(wy - whites[i].y);
      if (dw <= 0.006)
      {
         white = whites[i].name;
         break;
      }
   }

   /* The area against sRGB's: not a coverage figure, which needs the
    * two triangles intersected, but the size of what the display can
    * show against the size of what sRGB asks for. */
   area = edid_gamut_area(srgb);
   best = area > 0.0 ? edid_gamut_area(p) / area * 100.0 : 0.0;

   _len = strlcpy(s, gamut ? gamut : "custom primaries", len);
   if (white && _len < len)
      _len += snprintf(s + _len, len - _len, ", %s", white);
   if (best > 0.0 && _len < len)
      _len += snprintf(s + _len, len - _len, ", %.0f%% of sRGB area", best);
   return _len;
}

const char *modeline_edid_established_name(unsigned bit)
{
   static const char *names[17] = {
      "720x400 @ 70 Hz", "720x400 @ 88 Hz", "640x480 @ 60 Hz",
      "640x480 @ 67 Hz", "640x480 @ 72 Hz", "640x480 @ 75 Hz",
      "800x600 @ 56 Hz", "800x600 @ 60 Hz",
      "800x600 @ 72 Hz", "800x600 @ 75 Hz", "832x624 @ 75 Hz",
      "1024x768i @ 87 Hz", "1024x768 @ 60 Hz", "1024x768 @ 70 Hz",
      "1024x768 @ 75 Hz", "1280x1024 @ 75 Hz",
      "1152x870 @ 75 Hz"
   };
   return bit < 17 ? names[bit] : "";
}

size_t modeline_edid_vic_str(unsigned vic, char *s, size_t len)
{
   const edid_vic_t *v;
   if (!s || !len)
      return 0;
   if (vic == 0 || vic > sizeof(edid_vics) / sizeof(edid_vics[0]))
      return (size_t)snprintf(s, len, "VIC %u", vic);
   v = &edid_vics[vic - 1];
   return (size_t)snprintf(s, len, "%ux%u%c%u", v->w, v->h,
         v->i ? 'i' : 'p', v->hz);
}

const char *modeline_edid_ext_name(uint8_t tag)
{
   switch (tag)
   {
      case MODELINE_EDID_EXT_CTA:       return "CTA-861";
      case MODELINE_EDID_EXT_VTB:       return "VTB-EXT";
      case MODELINE_EDID_EXT_DI:        return "DI-EXT";
      case MODELINE_EDID_EXT_LS:        return "LS-EXT";
      case MODELINE_EDID_EXT_DPVL:      return "DPVL-EXT";
      case MODELINE_EDID_EXT_DISPLAYID: return "DisplayID";
      case MODELINE_EDID_EXT_BLOCKMAP:  return "Block Map";
      case MODELINE_EDID_EXT_VENDOR:    return "Manufacturer";
      default:                          return "Unknown";
   }
}

const char *modeline_edid_did_section_name(uint8_t version, uint8_t tag)
{
   if (version >= 0x20)
   {
      switch (tag)
      {
         case 0x20: return "Product Identification";
         case 0x21: return "Display Parameters";
         case 0x22: return "Type VII Timing";
         case 0x23: return "Type VIII Timing";
         case 0x24: return "Type IX Timing";
         case 0x25: return "Dynamic Video Timing Range";
         case 0x26: return "Display Interface Features";
         case 0x27: return "Stereo Display Interface";
         case 0x28: return "Tiled Display Topology";
         case 0x29: return "Container ID";
         case 0x2a: return "Type X Timing";
         case 0x2b: return "Adaptive Sync";
         case 0x32: return "Brightness Luminance Range";
         case 0x7e: return "Vendor Specific";
         case 0x7f: return "CTA DisplayID";
         default:   return "Unknown";
      }
   }
   switch (tag)
   {
      case 0x00: return "Product Identification";
      case 0x01: return "Display Parameters";
      case 0x02: return "Color Characteristics";
      case 0x03: return "Type I Timing";
      case 0x04: return "Type II Timing";
      case 0x05: return "Type III Timing";
      case 0x06: return "Type IV Timing";
      case 0x07: return "VESA Timing";
      case 0x08: return "CEA Timing";
      case 0x09: return "Video Timing Range";
      case 0x0a: return "Product Serial Number";
      case 0x0b: return "General Purpose ASCII String";
      case 0x0c: return "Display Device Data";
      case 0x0d: return "Interface Power Sequencing";
      case 0x0e: return "Transfer Characteristics";
      case 0x0f: return "Display Interface";
      case 0x10: return "Stereo Display Interface";
      case 0x11: return "Type V Timing";
      case 0x12: return "Tiled Display Topology";
      case 0x13: return "Type VI Timing";
      case 0x7f: return "Vendor Specific";
      default:   return "Unknown";
   }
}

/* ---- Ranges from the range limits descriptor ---- */

int modeline_edid_fill_ranges(const video_edid_info_t *info,
      video_modeline_range_t *range, int max)
{
   /* Each band: its limits in Hz and the preset whose first range
    * lends the blanking; NULL means VESA GTF */
   static const struct
   {
      double lo, hi;
      const char *tmpl;
   } bands[] = {
      { 14000.0, 20000.0, "arcade_15" },
      { 20000.0, 28000.0, "arcade_25" },
      { 28000.0, 40000.0, "arcade_31" },
      { 40000.0, 540000.0, NULL }
   };
   double hmin, hmax, vmin, vmax;
   int b, n = 0;

   if (!info || !range || max <= 0 || !info->has_range
         || !info->hfreq_min || !info->hfreq_max || !info->vfreq_min || !info->vfreq_max)
      return 0;

   /* The descriptor holds whole kHz and Hz, rounded by the monitor's
    * maker: a 15.734 kHz set that says 15-16 must still admit 15.734,
    * and one that says 15-15 must too, so the maxima extend to the
    * next whole unit */
   hmin = (double)info->hfreq_min * 1000.0;
   hmax = (double)info->hfreq_max * 1000.0 + 999.0;
   vmin = (double)info->vfreq_min;
   vmax = (double)info->vfreq_max + 0.99;
   if (vmin < 40.0)
      vmin = 40.0;
   if (vmax > 200.0)
      vmax = 200.0;
   if (hmax <= hmin || vmax <= vmin)
      return 0;

   for (b = 0; b < (int)(sizeof(bands) / sizeof(bands[0])) && n < max; b++)
   {
      double lo = hmin > bands[b].lo ? hmin : bands[b].lo;
      double hi = hmax < bands[b].hi ? hmax : bands[b].hi;
      video_modeline_range_t r;
      if (hi <= lo)
         continue;
      memset(&r, 0, sizeof(r));
      if (bands[b].tmpl)
      {
         video_modeline_range_t tmpl[MODELINE_MAX_RANGES];
         memset(tmpl, 0, sizeof(tmpl));
         if (modeline_monitor_set_preset(bands[b].tmpl, tmpl) < 1)
            continue;
         r = tmpl[0];
      }
      else
      {
         /* GTF blanking for the tallest picture the band's top rate
          * scans at 60 Hz with 5% vertical blanking, bounded to what
          * the generator lists */
         int lines_max = (int)(hi / (60.0 * 1.05));
         if (lines_max > 2048)
            lines_max = 2048;
         if (lines_max < 480)
            lines_max = 480;
         modeline_monitor_fill_vesa_range(&r, 480, lines_max);
      }
      r.hfreq_min = lo;
      r.hfreq_max = hi;
      r.vfreq_min = vmin;
      r.vfreq_max = vmax;
      if (modeline_monitor_evaluate_range(&r))
         continue;
      range[n++] = r;
   }
   return n;
}

int modeline_edid_super_width(const uint8_t *data, size_t len,
      double hfreq_max, int want)
{
   static const int widths[] = { 3840, 2560, 1920 };
   video_edid_info_t *info;
   double max_hz;
   int i, w = want;

   if (!data || len < MODELINE_EDID_SIZE || want < 1920 || hfreq_max <= 0.0)
      return want;
   info = (video_edid_info_t*)calloc(1, sizeof(*info));
   if (!info)
      return want;
   max_hz = (modeline_edid_parse(data, len, info) && info->has_range)
      ? (double)info->pclock_max * 1000000.0 : 0.0;
   free(info);
   if (max_hz <= 0.0)
      return want;

   /* A width needs width / 0.75 pixels per line at hfreq_max lines
    * per second; the first listed width at or under the wanted one
    * whose clock fits is the answer */
   for (i = 0; i < (int)(sizeof(widths) / sizeof(widths[0])); i++)
   {
      if (widths[i] > want)
         continue;
      w = widths[i];
      if ((double)w / 0.75 * hfreq_max <= max_hz)
         return w;
   }
   return w;
}

/* ---- Synthesis ---- */

/* One 18-byte detailed timing descriptor */
static void edid_write_dtd(uint8_t *d, const video_edid_timing_t *t,
      unsigned width_mm, unsigned height_mm)
{
   unsigned pclock_10k = (t->pclock + 5000) / 10000;
   unsigned hblank     = t->hblank;
   unsigned vblank     = t->vblank;

   if (pclock_10k > 0xffff)
      pclock_10k = 0xffff;
   d[0]  = (uint8_t)(pclock_10k & 0xff);
   d[1]  = (uint8_t)(pclock_10k >> 8);
   d[2]  = (uint8_t)(t->hactive & 0xff);
   d[3]  = (uint8_t)(hblank & 0xff);
   d[4]  = (uint8_t)((((t->hactive >> 8) & 0x0f) << 4) | ((hblank >> 8) & 0x0f));
   d[5]  = (uint8_t)(t->vactive & 0xff);
   d[6]  = (uint8_t)(vblank & 0xff);
   d[7]  = (uint8_t)((((t->vactive >> 8) & 0x0f) << 4) | ((vblank >> 8) & 0x0f));
   d[8]  = (uint8_t)(t->hfront & 0xff);
   d[9]  = (uint8_t)(t->hsync & 0xff);
   d[10] = (uint8_t)(((t->vfront & 0x0f) << 4) | (t->vsync & 0x0f));
   d[11] = (uint8_t)((((t->hfront >> 8) & 0x03) << 6)
                   | (((t->hsync  >> 8) & 0x03) << 4)
                   | (((t->vfront >> 4) & 0x03) << 2)
                   |  ((t->vsync  >> 4) & 0x03));
   d[12] = (uint8_t)(width_mm & 0xff);
   d[13] = (uint8_t)(height_mm & 0xff);
   d[14] = (uint8_t)((((width_mm >> 8) & 0x0f) << 4) | ((height_mm >> 8) & 0x0f));
   d[15] = 0;
   d[16] = 0;
   /* interlace, digital separate sync, polarities */
   d[17] = (uint8_t)((t->interlace ? 0x80 : 0x00) | 0x18
         | (t->vsync_pos ? 0x04 : 0x00) | (t->hsync_pos ? 0x02 : 0x00));
}

/* A 0xFC / 0xFE / 0xFF string descriptor, newline-terminated and
 * space-padded the way the spec asks */
static void edid_write_text(uint8_t *d, uint8_t tag, const char *s)
{
   int i;
   memset(d, 0, 18);
   d[3] = tag;
   for (i = 0; i < 13 && s && s[i]; i++)
      d[5 + i] = (uint8_t)s[i];
   if (i < 13)
      d[5 + i++] = 0x0a;
   for (; i < 13; i++)
      d[5 + i] = 0x20;
}

/* A 10-bit fraction of 1.0, which is how the chromaticity bytes hold
 * a coordinate */
static unsigned edid_chroma10(unsigned thousandths)
{
   return (thousandths * 1024u + 500u) / 1000u;
}

size_t modeline_edid_synthesize(const video_edid_synth_t *in,
      uint8_t *out, size_t max)
{
   static const uint8_t header[8] =
      { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
   unsigned checksum = 0;
   unsigned vmin, vmax, hmin_khz, hmax_khz;
   int i, slot;

   if (!in || !out || max < MODELINE_EDID_SIZE || in->n_timings < 1)
      return 0;

   memset(out, 0, MODELINE_EDID_SIZE);
   memcpy(out, header, sizeof(header));

   /* Vendor and product */
   out[8]  = (uint8_t)((in->vendor >> 8) & 0xff);
   out[9]  = (uint8_t)(in->vendor & 0xff);
   out[10] = (uint8_t)(in->product & 0xff);
   out[11] = (uint8_t)((in->product >> 8) & 0xff);
   out[12] = (uint8_t)(in->serial & 0xff);
   out[13] = (uint8_t)((in->serial >> 8) & 0xff);
   out[14] = (uint8_t)((in->serial >> 16) & 0xff);
   out[15] = (uint8_t)((in->serial >> 24) & 0xff);
   out[16] = 0;  /* week: not reported */
   out[17] = (in->year >= 1990 && in->year < 2245)
      ? (uint8_t)(in->year - 1990) : 0;
   out[18] = 1;
   out[19] = 4;  /* the 1.4 encodings are what this fills */

   /* Digital input, bit depth and interface where they are known */
   out[20] = 0x80;
   if (in->bit_depth >= 6 && in->bit_depth <= 16)
      out[20] |= (uint8_t)((((in->bit_depth - 4) / 2) & 0x07) << 4);
   out[20] |= (uint8_t)(in->edid_interface & 0x0f);

   /* Physical size, in whole centimetres as the block stores it */
   out[21] = (uint8_t)((in->width_mm  + 5) / 10);
   out[22] = (uint8_t)((in->height_mm + 5) / 10);
   /* Gamma, when the profile gave one; 0xff is "undefined" */
   out[23] = (in->gamma_x100 >= 100 && in->gamma_x100 <= 355)
      ? (uint8_t)(in->gamma_x100 - 100) : 0xff;
   /* Preferred timing is the first descriptor, continuous frequency,
    * plus whatever colour formats the source reported. No
    * power-management claims and no sRGB claim: the source said
    * nothing about either. */
   out[24] = 0x02 | 0x01;
   if (in->ycbcr444)
      out[24] |= 0x08;
   if (in->ycbcr422)
      out[24] |= 0x10;

   /* Chromaticity, when the display's colour profile supplied the
    * primaries; all zero otherwise, the encoding for "not stated".
    * Inventing primaries here would read as measured data. */
   if (in->white_x || in->red_x)
   {
      unsigned c[8];
      c[0] = edid_chroma10(in->red_x);   c[1] = edid_chroma10(in->red_y);
      c[2] = edid_chroma10(in->green_x); c[3] = edid_chroma10(in->green_y);
      c[4] = edid_chroma10(in->blue_x);  c[5] = edid_chroma10(in->blue_y);
      c[6] = edid_chroma10(in->white_x); c[7] = edid_chroma10(in->white_y);
      /* the low two bits of each live packed in bytes 25-26 */
      out[25] = (uint8_t)(((c[0] & 3) << 6) | ((c[1] & 3) << 4)
                        | ((c[2] & 3) << 2) |  (c[3] & 3));
      out[26] = (uint8_t)(((c[4] & 3) << 6) | ((c[5] & 3) << 4)
                        | ((c[6] & 3) << 2) |  (c[7] & 3));
      for (i = 0; i < 8; i++)
         out[27 + i] = (uint8_t)(c[i] >> 2);
   }

   /* No established or standard timings: the source reports its modes
    * as detailed timings, and a guessed DMT bitmap would be a claim
    * nothing made. 0x01 is the unused standard-timing encoding. */
   for (i = 0; i < 8; i++)
      out[38 + i * 2] = out[39 + i * 2] = 0x01;

   /* Descriptor 1: the preferred timing */
   edid_write_dtd(out + 54, &in->timing[0], in->width_mm, in->height_mm);

   /* Descriptors 2-4, filled in order of usefulness until the four
    * slots run out: a second timing, the range limits, the monitor
    * name, then the origin note */
   vmin     = in->vfreq_min;
   vmax     = in->vfreq_max;
   hmin_khz = (in->hfreq_min + 999) / 1000;
   hmax_khz = (in->hfreq_max + 999) / 1000;
   slot     = 1;

   if (in->n_timings > 1 && slot < 4)
      edid_write_dtd(out + 54 + slot++ * 18, &in->timing[1],
            in->width_mm, in->height_mm);

   if (vmin && vmax && hmin_khz && hmax_khz
         && vmax < 256 && hmax_khz < 256 && slot < 4)
   {
      uint8_t *d = out + 54 + slot++ * 18;
      memset(d, 0, 18);
      d[3]  = 0xfd;
      d[5]  = (uint8_t)vmin;
      d[6]  = (uint8_t)vmax;
      d[7]  = (uint8_t)hmin_khz;
      d[8]  = (uint8_t)hmax_khz;
      d[9]  = in->pclock_max
         ? (uint8_t)((in->pclock_max / 1000000 + 9) / 10) : 0xff;
      d[10] = 0x01; /* limits only: no GTF or CVT formula is implied */
      d[11] = 0x0a;
      for (i = 12; i < 18; i++)
         d[i] = 0x20;
   }

   if (in->name[0] && slot < 4)
      edid_write_text(out + 54 + slot++ * 18, 0xfc, in->name);
   if (in->text[0] && slot < 4)
      edid_write_text(out + 54 + slot++ * 18, 0xfe, in->text);

   out[126] = in->cta ? 1 : 0;
   for (i = 0; i < 127; i++)
      checksum += out[i];
   out[127] = (uint8_t)((256 - (checksum & 0xff)) & 0xff);

   /* A CTA-861 extension carrying only what was reported: no video
    * data block, since a native panel timing has no VIC to name, and
    * no audio data block, since a panel that cannot make a sound has
    * no descriptor to give. Revision 3, one native detailed timing,
    * no basic audio. */
   if (in->cta && max >= MODELINE_EDID_SIZE * 2)
   {
      uint8_t *e  = out + MODELINE_EDID_SIZE;
      unsigned p  = 4;
      memset(e, 0, MODELINE_EDID_SIZE);
      e[0] = MODELINE_EDID_EXT_CTA;
      e[1] = 3;
      /* No native detailed timings in this block: the base block
       * already carries the panel's timing and repeating it here
       * would read as a second mode. */
      e[3] = (uint8_t)((in->ycbcr444 ? 0x20 : 0)
                     | (in->ycbcr422 ? 0x10 : 0));
      if (in->cta_colorimetry)
      {
         e[p++] = (uint8_t)((7 << 5) | 3);   /* extended tag, 3 bytes */
         e[p++] = 0x05;                      /* colorimetry data block */
         e[p++] = in->cta_colorimetry;
         e[p++] = 0x00;                      /* no gamut metadata profiles */
      }
      if (in->cta_hdr_eotf)
      {
         unsigned len = in->cta_hdr_max_lum ? 4 : 2;
         e[p++] = (uint8_t)((7 << 5) | (len + 1));
         e[p++] = 0x06;                      /* HDR static metadata */
         e[p++] = in->cta_hdr_eotf;
         e[p++] = 0x01;                      /* static metadata type 1 */
         if (in->cta_hdr_max_lum)
         {
            e[p++] = in->cta_hdr_max_lum;
            e[p++] = 0x00;                   /* frame average: not reported */
         }
      }
      /* Byte 2 points past the data blocks, where detailed timings
       * would start; the zeros there say there are none */
      e[2] = (uint8_t)p;
      checksum = 0;
      for (i = 0; i < 127; i++)
         checksum += e[i];
      e[127] = (uint8_t)((256 - (checksum & 0xff)) & 0xff);
      return MODELINE_EDID_SIZE * 2;
   }
   return MODELINE_EDID_SIZE;
}
#endif
