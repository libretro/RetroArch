/* Compile the contour table once, including in menus built without XMB. */
#include "xmb_monochrome.inc"

/* Entries in a bucket have exactly len bytes before ".png". */
static size_t xmb_mono_find_png(const char *name, size_t len, bool paired)
{
   size_t i, end, bucket;
   unsigned tag, mask;
   if (!len || len >= ARRAY_SIZE(xmb_mono_png_offsets) / 4)
      return ARRAY_SIZE(xmb_mono_icons);
   /* Split equal lengths using the middle byte and both ends. */
   tag = (unsigned)(*name ^ name[len-1]);
   bucket = 4 * len + ((name[len / 2] ^ tag) & 3);
   /* The tag is only a filter. Always verify the full basename. */
   tag = (tag << 11) & XMB_MONO_PNG_TAG_MASK;
   mask = XMB_MONO_PNG_TAG_MASK | (paired ? 0x8000u : 0);
   tag |= paired ? 0x8000u : 0;
   end = xmb_mono_png_offsets[bucket + 1];
   for (i = xmb_mono_png_offsets[bucket]; i < end; i++)
   {
      unsigned entry = xmb_mono_png_ids[i];
      unsigned index = entry & (0x7fff ^ XMB_MONO_PNG_TAG_MASK);
      if ((entry & mask) == tag
            && !memcmp(name, xmb_mono_name(index), len))
         return index;
   }
   return ARRAY_SIZE(xmb_mono_icons);
}

static size_t xmb_mono_find_len(const char *name, size_t len)
{
   size_t lo = ARRAY_SIZE(xmb_mono_png_ids);
   size_t hi = ARRAY_SIZE(xmb_mono_icons);
   if (*name != '~')
   {
      if (!len)
         len = strlen(name);
      if (len <= 4 || memcmp(name + len - 4, ".png", 4))
         return hi;
      return xmb_mono_find_png(name, len - 4, false);
   }
   /* Internal family symbols follow the PNGs in sorted order. */
   while (lo < hi)
   {
      size_t i = lo + (hi - lo) / 2;
      int diff = strcmp(name + 1, xmb_mono_name(i) + 1);
      if (!diff)
         return i;
      if (diff < 0)
         hi = i;
      else
         lo = i + 1;
   }
   return ARRAY_SIZE(xmb_mono_icons);
}

static size_t xmb_mono_find(const char *name)
{
   return xmb_mono_find_len(name, 0);
}

/* Only paired system artwork can override a platform alias. An arbitrary
 * playlist name must not select a settings or navigation glyph. */
unsigned menu_playlist_icon_id(const char *name)
{
   unsigned platform;
   size_t len, index;
   if (string_is_empty(name))
      return MENU_PLATFORM_NONE;
   len = strlen(name);
   platform = menu_system_platform_span(name, len);
   if (platform && string_is_equal_noncase(name, menu_platform_names[platform]))
      return platform;
   index = xmb_mono_find_png(name, len, true);
   /* Keep the platform for theme colours and console views. */
   return index < ARRAY_SIZE(xmb_mono_icons)
         ? ((unsigned)index + 1) * MENU_PLATFORM_COUNT + platform : platform;
}

static size_t menu_mono_index(unsigned id)
{
   const char *name;
   if (!id)
      return ARRAY_SIZE(xmb_mono_icons);
   if (id >= MENU_PLATFORM_COUNT)
      return id / MENU_PLATFORM_COUNT - 1;
   switch (id)
   {
      case MENU_PLATFORM_NAOMI2: name = "SEGA - NAOMI 2.png"; break;
      case MENU_PLATFORM_MAC:    name = "Apple - Macintosh II.png"; break;
      case MENU_PLATFORM_PALM:   name = "Mobile - Palm OS.png"; break;
      case MENU_PLATFORM_JAVA:   name = "Mobile - J2ME.png"; break;
      case MENU_PLATFORM_TI83:   name = "Texas Instruments - TI-83.png"; break;
      case MENU_PLATFORM_IMAGE:  name = "image.png"; break;
      case MENU_PLATFORM_AUDIO:  name = "~core-DISC"; break;
      case MENU_PLATFORM_CAMERA: name = "~core-CAPTURE"; break;
      case MENU_PLATFORM_PCW:    name = "~core-PCW"; break;
      case MENU_PLATFORM_X16:    name = "~core-X16"; break;
      default:
         name = menu_platform_names[id];
         if (*name != '~')
            return xmb_mono_find_png(name, strlen(name), false);
         break;
   }
   return xmb_mono_find(name);
}

const uint16_t *menu_system_contour(unsigned id, unsigned *count)
{
   size_t index = menu_mono_index(id);
   if (index >= ARRAY_SIZE(xmb_mono_icons))
      return NULL;
   *count = xmb_mono_icons[index].count;
   return xmb_mono_points + xmb_mono_icons[index].start;
}

/* Three-button Mega Drive pad. The 32X and Mega-CD share the base
 * contour, so replace the D-pad only on the Genesis artwork. */
static void menu_mono_genesis_pad(uint32_t *p, unsigned side)
{
   int x, y;
   int step = 256 / side;
   int cx = 60 / step, cy = 132 / step;
   /* The rocker, bezel and arrows share all eight symmetries.
    * Sample one octant in eighths of a design pixel. */
   for (y = 0; y < 36 / step; y++)
      for (x = 0; x <= y; x++)
      {
         uint32_t *top = p + (cy - 1 - y) * side + cx;
         uint32_t *bottom = p + (cy + y) * side + cx;
         uint32_t color;
         unsigned i, j, coverage = 0;
         for (j = 0; j < 4; j++)
            for (i = 0; i < 4; i++)
            {
               int dx = (8*x + 2*i + 1) * step;
               int dy = (8*y + 2*j + 1) * step;
               int r2 = dx*dx + dy*dy;
               int along = MAX(dx, dy);
               int across = MIN(dx, dy);
               int u = MAX(along - 19*8, 0);
               int v = MAX(across - 3*8, 0);
               /* Recessed rocker, bezel and four outward pointers. */
               if (r2 >= 36*36*64 || r2 < 4*4*64)
                  coverage += 255;
               else if (r2 >= 26*26*64 && r2 < 33*33*64)
                  coverage += along >= 28*8 && along + 2*across <= 33*8 + 4 ? 0 : 220;
               else if (r2 < 22*22*64 && u*u + v*v >= 3*3*64)
               {
                  int a = MAX(9*8 - across, 0);
                  int b = MAX(9*8 - along, 0);
                  /* Four diagonal arrows on the rocker face. */
                  if (along <= 14*8 && along + across >= 22*8)
                     continue;
                  if (a*a + b*b <= 3*3*64)
                     coverage += 160;
               }
            }
         color = (((coverage + 8) / 16) << 24) | 0xffffffu;
         top[-1 - x] = top[x] = bottom[-1 - x] = bottom[x] = color;
         if (x != y)
         {
            top = p + (cy - 1 - x) * side + cx;
            bottom = p + (cy + x) * side + cx;
            top[-1 - y] = top[y] = bottom[-1 - y] = bottom[y] = color;
         }
      }
}

/* Keep the shell and face buttons from the playlist contour. Sample
 * each inset control on the same 256-unit canvas at both resolutions. */
static void menu_mono_x360(uint32_t *p, unsigned side)
{
   enum
   {
      X360_STICK, X360_ROCKER, X360_GUIDE, X360_BACK_KEY
   };
   static const struct
   {
      unsigned x, y, radius, kind;
   } controls[] = {
      {60,90,18,X360_STICK}, {92,130,24,X360_ROCKER},
      {128,92,16,X360_GUIDE}, {102,90,8,X360_BACK_KEY}
   };
   unsigned step = 256 / side;
   unsigned k, x, y;
   /* Mirror the curved shoulder cap and its recessed lower seam. */
   for (y = 46 / step; y < 72 / step; y++)
      for (x = 46 / step; x < 84 / step; x++)
      {
         unsigned i, j, coverage = 0, keep = 0;
         unsigned pos = y * side + x;
         unsigned mirror = y * side + side - 1 - x;
         for (j = 0; j < 4; j++)
            for (i = 0; i < 4; i++)
            {
               int dx = (int)((8*x + 2*i + 1) * step) - 70*8;
               int dy = (int)((8*y + 2*j + 1) * step) - 52*8 - dx*dx/512;
               int u = MAX(abs(dx + 5*8) - 14*8, 0);
               int v = MAX(abs(dy) - 2*8, 0);
               if (u*u + v*v < 3*3*64)
                  coverage += 205;
               else if (u >= 3*8 || dy < 0 || dy >= 8*8)
                  keep++;
            }
         p[pos] = (((coverage + keep * (p[pos] >> 24) + 8) / 16) << 24) | 0xffffffu;
         p[mirror] = (((coverage + keep * (p[mirror] >> 24) + 8) / 16) << 24) | 0xffffffu;
      }
   for (k = 0; k < ARRAY_SIZE(controls); k++)
   {
      unsigned cx = controls[k].x, cy = controls[k].y;
      unsigned radius = controls[k].radius;
      unsigned kind = controls[k].kind;
      /* Only the Guide differs above and below its centre. Back and
       * Start mirror each other across the centre of the controller. */
      unsigned left = kind == X360_BACK_KEY ? cx - radius : cx;
      unsigned top = kind == X360_GUIDE ? cy - radius : cy;
      for (y = top / step; y < (cy + radius) / step; y++)
         for (x = left / step; x < (cx + radius) / step; x++)
         {
            unsigned i, j, coverage = 0;
            unsigned mx = (kind == X360_BACK_KEY ? side : 2 * cx / step) - 1 - x;
            unsigned my = 2 * cy / step - 1 - y;
            uint32_t color;
            for (j = 0; j < 4; j++)
               for (i = 0; i < 4; i++)
               {
                  int dx = (int)((8*x + 2*i + 1) * step) - (int)cx*8;
                  int dy = (int)((8*y + 2*j + 1) * step) - (int)cy*8;
                  int r2 = dx*dx + dy*dy;
                  int u = MAX(abs(dx), abs(dy));
                  int v = MIN(abs(dx), abs(dy));
                  unsigned alpha = 255;
                  switch (kind)
                  {
                     case X360_STICK:
                        if (r2 < 17*17*64)
                        {
                           int d = u - 9*8;
                           alpha = r2 >= 13*13*64 ? 0 :
                                 d*d + v*v < 2*2*64 ? 190 : 70;
                        }
                        break;
                     case X360_ROCKER:
                        if (r2 < 23*23*64)
                        {
                           int a = MAX(12*8 - u, 0);
                           int b = MAX(12*8 - v, 0);
                           alpha = r2 >= 20*20*64 ? 0 :
                                 a*a + b*b > 6*6*64 ? 45 : 165;
                        }
                        break;
                     case X360_GUIDE:
                        if (r2 < 15*15*64)
                        {
                           /* High crossing, swept crown and tapered legs. */
                           int arc = abs(dy + 5*8);
                           int curve = dy < -5*8 ? arc + arc*arc/34 :
                                 arc - arc*arc/310;
                           int width = dy < -5*8 ? 26 + arc/3 :
                                 MAX(0, 26 - arc/5);
                           /* Four independent player indicators. */
                           if (r2 >= 12*12*64)
                              alpha = v < 12 ? 255 : 0;
                           else if (abs(abs(dx) - curve) < width)
                              alpha = 0;
                        }
                        break;
                     default:
                        if (9*dx*dx + 16*dy*dy < 9*8*8*64)
                        {
                           int dir = -dx;
                           alpha = dir >= -2*8 && dir + 2*abs(dy) < 5*8 ? 225 : 0;
                        }
                        break;
                  }
                  coverage += alpha;
               }
            color = (((coverage + 8) / 16) << 24) | 0xffffffu;
            p[y * side + x] = p[y * side + mx] = color;
            if (kind != X360_GUIDE)
               p[my * side + x] = p[my * side + mx] = color;
            if (kind == X360_STICK)
            {
               /* The right stick is 100 units right and 40 down. */
               uint32_t *right = p + (40 * side + 100) / step;
               right[y * side + x] = right[y * side + mx] =
                     right[my * side + x] = right[my * side + mx] = color;
            }
         }
   }
}

/* Japanese Saturn pad, mirrored about the centre of the 256-unit canvas. */
void menu_mono_saturn(uint32_t *p, unsigned side)
{
   static const unsigned buttons[][3] = {
      {171,158,12}, {195,142,12}, {222,131,12},
      {163,134,9}, {184,118,9}, {208,108,9}
   };
   unsigned step = 256 / side;
   unsigned x, y, i, j;
   for (i = 0; i < side * side; i++)
      p[i] = 0xffffffu;
   /* Sample the shell vertically. The shoulders sit above the lip
    * of the faceplate and the lower grips turn up into a shallow arch. */
   for (x = 10 / step; x < side / 2; x++)
   {
      unsigned column[136] = {0};
      for (i = 0; i < 4; i++)
      {
         double d = 128 - (x + (i + 0.5) / 4) * step;
         double t = (d - 54) / 64;
         double g = (d - 84) / 34;
         double c = (d - 68) / 25;
         double top = d < 54 ? 66 + 8 * (1 - d*d/2916) * (1 - d*d/2916)
               : 151 - 85 * sqrt(1 - t*t);
         double bottom = d < 66 ? 168 + 20 * d*d/4356
               : 151 + 44 * sqrt(1 - g*g);
         double cap = fabs(c) < 1 ? top - 6 * sqrt(1 - c*c) : top;
         double lip = 84 + 10 * d*d/10000;
         double base = 193 - 10 * d*d/10000;
         unsigned solid_start, solid_end;
         if (d > 76)
         {
            double q = (d - 76) / 35;
            double extent = q < 1 ? sqrt(1 - q*q) : 0;
            lip += 43 * (1 - extent);
            base -= 43 * (1 - extent);
         }
         /* Inside both the faceplate and shell, beyond the shoulder
          * seam, opacity and face coverage are both one. */
         solid_start = (unsigned)(MAX(lip, top + 1.25) / step) + 1;
         solid_end = (unsigned)(MIN(base, bottom) / step);
         for (j = 60 / step; j < 196 / step; j++)
         {
            double v = (j + 0.5) * step;
            double opacity, shoulder, face, tone;
            if (j >= solid_start && j < solid_end)
            {
               column[j - 60 / step] += 255;
               continue;
            }
            opacity = MIN(1.0, MAX(0.0, (v - cap) / step + 0.5))
                  * MIN(1.0, MAX(0.0, (bottom - v) / step + 0.5));
            shoulder = MIN(1.0, MAX(0.0, (v - top) / step + 0.5));
            face = MIN(1.0, MAX(0.0, (MIN(v - lip, base - v) / step + 0.5)));
            tone = 150 + 59 * shoulder + 46 * face;
            if (cap < top - 1)
               tone -= 140 * MAX(0.0, MIN(1.0, (1.25 - fabs(v - top)) / step + 0.5));
            column[j - 60 / step] += (unsigned)(opacity * tone + 0.5);
         }
      }
      for (y = 60 / step; y < 196 / step; y++)
         p[y * side + x] = p[y * side + side - 1 - x] =
               (((column[y - 60 / step] + 2) / 4) << 24) | 0xffffffu;
   }

   /* Two staggered arcs of buttons and a horizontal Start oval. */
   for (i = 0; i <= ARRAY_SIZE(buttons); i++)
   {
      bool start = i == ARRAY_SIZE(buttons);
      unsigned cx = start ? 128 : buttons[i][0];
      unsigned cy = start ? 158 : buttons[i][1];
      unsigned r = start ? 11 : buttons[i][2];
      for (y = (cy - r - 1) / step; y <= (cy + r) / step; y++)
         for (x = (cx - r - 1) / step; x <= (cx + r) / step; x++)
         {
            double dx = (x + 0.5) * step - cx;
            double dy = ((y + 0.5) * step - cy) * (start ? 2 : 1);
            double a = (sqrt(dx*dx + dy*dy) - r) / step + 0.5;
            if (a < 1)
               p[y * side + x] = ((unsigned)(MAX(0.0, a) * 255 + 0.5) << 24) | 0xffffffu;
         }
   }

   /* The disc, raised cross and thumb recess share both axes.
    * Reflect one quadrant about (62, 136) in design space. */
   for (y = 136 / step; y < 166 / step; y++)
      for (x = 62 / step; x < 92 / step; x++)
      {
         unsigned mx = 124 / step - 1 - x;
         unsigned my = 272 / step - 1 - y;
         unsigned coverage = 0;
         for (j = 0; j < 4; j++)
            for (i = 0; i < 4; i++)
            {
               int dx = (int)((8*x + 2*i + 1) * step) - 62*8;
               int dy = (int)((8*y + 2*j + 1) * step) - 136*8;
               int r2 = dx*dx + dy*dy;
               int u = MAX(14*8 - dx, 0);
               int v = MAX(14*8 - dy, 0);
               if (r2 >= 29*29*64)
                  coverage += 255;
               else if (r2 < 4*4*64)
                  coverage += 190;
               else if (r2 < 26*26*64)
                  coverage += u*u + v*v > 7*7*64 ? 36 : 144;
            }
         p[y * side + x] = p[y * side + mx] =
               p[my * side + x] = p[my * side + mx] =
               (((coverage + 8) / 16) << 24) | 0xffffffu;
      }
}


/* Controller S. Keep the playlist shell and ABXY diamond, then shade
 * the handgrips and sample the recessed controls in design space. */
static void menu_mono_xbox_s(uint32_t *p, unsigned side)
{
   enum { OG_STICK, OG_PAD, OG_JEWEL, OG_BACK, OG_START, OG_WHITE, OG_BLACK };
   static const struct
   {
      unsigned x, y, radius, kind;
   } controls[] = {
      {70,92,20,OG_STICK},
      {96,130,24,OG_PAD}, {128,92,22,OG_JEWEL},
      {46,118,8,OG_BACK}, {62,134,8,OG_START},
      {194,138,10,OG_WHITE}, {210,122,10,OG_BLACK}
   };
   unsigned step = 256 / side;
   unsigned x, y, k;
   for (y = 114 / step; y < 208 / step; y++)
      for (x = 20 / step; x < side / 2; x++)
      {
         double u = (x + 0.5) * step - 32;
         double v = (y + 0.5) * step - 114;
         double seam = u - v*v / 64;
         /* Project the pixel width onto the curved grip seam and
          * blend both edges of the narrow inset independently. */
         double width = step * (1.0 + v / 32.0);
         if (seam >= 1.0 + width * 0.5)
            break;
         {
            unsigned pos = y * side + x;
            unsigned mirror = y * side + side - 1 - x;
            double grip = 0.5 - (seam + 2.0) / width;
            double face = 0.5 + (seam - 1.0) / width;
            unsigned tone = (unsigned)(108.5
                  + 77 * MIN(1.0, MAX(0.0, grip))
                  + 147 * MAX(0.0, face));
            p[pos] = (((p[pos] >> 24) * tone / 255) << 24) | 0xffffffu;
            p[mirror] = (((p[mirror] >> 24) * tone / 255) << 24) | 0xffffffu;
         }
      }

   for (k = 0; k < ARRAY_SIZE(controls); k++)
   {
      unsigned cx = controls[k].x, cy = controls[k].y;
      unsigned radius = controls[k].radius;
      unsigned kind = controls[k].kind;
      bool directional = kind == OG_BACK || kind == OG_START;
      unsigned left = directional ? cx - radius : cx;
      for (y = cy / step; y < (cy + radius) / step; y++)
         for (x = left / step; x < (cx + radius) / step; x++)
         {
            unsigned i, j, coverage = 0, keep = 0;
            unsigned mx = 2 * cx / step - 1 - x;
            unsigned my = 2 * cy / step - 1 - y;
            for (j = 0; j < 4; j++)
               for (i = 0; i < 4; i++)
               {
                  int dx = (int)((8*x + 2*i + 1) * step) - (int)cx*8;
                  int dy = (int)((8*y + 2*j + 1) * step) - (int)cy*8;
                  int r2 = dx*dx + dy*dy;
                  int u = MAX(abs(dx), abs(dy));
                  int v = MIN(abs(dx), abs(dy));
                  unsigned alpha = 0;
                  switch (kind)
                  {
                     case OG_STICK:
                     {
                        int d = u - 9*8;
                        alpha = 255;
                        if (r2 < 19*19*64)
                           alpha = r2 >= 15*15*64 ? 0 :
                                 r2 >= 12*12*64 ? 145 :
                                 d*d + v*v < 2*2*64 ? 175 : 52;
                        break;
                     }
                     case OG_PAD:
                        if (r2 < 23*23*64)
                        {
                           int a = MAX(9*8 - u, 0);
                           int b = MAX(9*8 - v, 0);
                           alpha = r2 >= 20*20*64 ? 0 :
                                 a*a + b*b > 3*3*64 ? 30 : 156;
                        }
                        else
                           keep++;
                        break;
                     case OG_JEWEL:
                        if (r2 < 21*21*64)
                        {
                           int arm = abs(abs(dx) - abs(dy)*5/4);
                           alpha = r2 >= 18*18*64 ? 0 :
                                 r2 >= 16*16*64 ? 148 :
                                 arm + u/3 < 5*8 ? 245 : 28;
                        }
                        else
                           keep++;
                        break;
                     case OG_BACK:
                     case OG_START:
                     {
                        int dir = kind == OG_BACK ? -dx : dx;
                        if (r2 < 8*8*64)
                           alpha = dir >= -2*8 && dir + 2*abs(dy) < 5*8 ? 215 : 0;
                        else
                           keep++;
                        break;
                     }
                     default:
                        if (r2 < 9*9*64)
                           alpha = r2 >= 6*6*64 ? 0 :
                                 kind == OG_WHITE ? 235 : 55;
                        else
                           keep++;
                        break;
                  }
                  coverage += alpha;
               }
            /* Retain the original shell alpha separately at each
             * reflected pixel. Back and Start only mirror vertically. */
            for (i = 0; i < (directional ? 2u : 4u); i++)
            {
               unsigned pos = (i & 1 ? my : y) * side + (i & 2 ? mx : x);
               unsigned sum = coverage + keep * (p[pos] >> 24);
               p[pos] = (((sum + 8) / 16) << 24) | 0xffffffu;
               /* The sticks replace the shell completely. */
               if (kind == OG_STICK)
                  p[pos + (40 * side + 94) / step] = p[pos];
            }
         }
   }
}

/* Equal contour ranges can have different final artwork. Keep the
 * renderer and playlist texture cache on the same classification. */
enum menu_mono_detail
{
   MENU_MONO_PLAIN,
   MENU_MONO_GENESIS,
   MENU_MONO_XBOX,
   MENU_MONO_X360,
   MENU_MONO_C128,
   MENU_MONO_ST_TAPES,
   MENU_MONO_SATURN
};

static enum menu_mono_detail menu_mono_detail_for(const char *name)
{
   if (string_is_equal(name, "Sega - Mega Drive - Genesis.png"))
      return MENU_MONO_GENESIS;
   if (string_is_equal(name, "Microsoft - Xbox.png"))
      return MENU_MONO_XBOX;
   if (string_is_equal(name, "Microsoft - Xbox 360.png"))
      return MENU_MONO_X360;
   if (string_is_equal(name, "Commodore - 128.png"))
      return MENU_MONO_C128;
   if (string_is_equal(name, "Atari - ST (Tapes).png"))
      return MENU_MONO_ST_TAPES;
   if (string_is_equal(name, "Sega - Saturn.png"))
      return MENU_MONO_SATURN;
   return MENU_MONO_PLAIN;
}

static void menu_mono_finish(uint32_t *p, unsigned side, enum menu_mono_detail detail)
{
   unsigned x, y;
   unsigned step = 256 / side;
   if (detail == MENU_MONO_GENESIS)
      menu_mono_genesis_pad(p, side);
   else if (detail == MENU_MONO_XBOX)
      menu_mono_xbox_s(p, side);
   else if (detail == MENU_MONO_X360)
      menu_mono_x360(p, side);
   else if (detail == MENU_MONO_C128)
   {
      /* Preserve the traced keybed inside the translucent rim. */
      for (y = 44 / step; y < 216 / step; y++)
      {
         double v = (y + 0.5) * step;
         double edge = v < 108 ? 20 - (v - 52) / 7 :
               v < 116 ? 12 - (v - 108) / 2 : 8;
         if (v < 52)
            edge = 28 - sqrt(64 - (52 - v) * (52 - v));
         else if (v > 208)
            edge = 16 - sqrt(64 - (v - 208) * (v - 208));
         /* Skip the distance calculation across the transparent margin. */
         for (x = 0; x < (unsigned)edge / step - 1; x++)
            p[y * side + x] = p[(y + 1) * side - 1 - x] = 0xffffffu;
         for (; x < side / 2; x++)
         {
            double u = (x + 0.5) * step;
            double distance = MIN(u - edge, MIN(v - 44, 216 - v));
            unsigned alpha;
            double width = step * 0.65;
            if (distance >= 8 + width)
               break;
            if (distance < width)
               alpha = distance <= -width ? 0 : (unsigned)(64 + distance * 64 / width);
            else if (distance > 8 - width && v >= 52 && v < 208)
               alpha = 128 + (unsigned)((p[y * side + x] >> 24) > 128
                     ? (distance - 8 + width) * 63.5 / width : 0);
            else
               alpha = 128;
            p[y * side + x] = p[(y + 1) * side - 1 - x] =
                  (alpha << 24) | 0xffffffu;
         }
      }
   }
   else if (detail == MENU_MONO_ST_TAPES)
   {
      /* Square key corners before applying the source's soft edge
       * once along each axis. Retain the unfiltered previous sample. */
      unsigned weight = 30 / step;
      unsigned width = 224 / step;
      unsigned height = 108 / step;
      uint32_t *base = p + (72 * side + 16) / step;
      unsigned centre = 256 - 2 * weight;
      for (y = 124 / step; y < 176 / step; y++)
         for (x = 20 / step; x < 236 / step; x++)
            p[y * side + x] = p[y * side + x] >> 31 ? 0xffffffffu : 0xffffffu;
      for (y = 0; y < height; y++)
      {
         uint32_t *row = base + y * side;
         unsigned left = 0;
         for (x = 0; x < width; x += 2)
         {
            unsigned a = row[x] >> 24;
            unsigned b = row[x + 1] >> 24;
            unsigned right = row[x + 2] >> 24;
            /* Each weighted sum including rounding fits in 16 bits.
             * Keep the two filtered alphas together for the next pass. */
            uint32_t sum = ((left + b) | ((a + right) << 16)) * weight
                  + (a | (b << 16)) * centre;
            row[x] = ((sum + 0x00800080u) >> 8) & 0x00ff00ffu;
            left = b;
         }
      }
      for (x = 0; x < width; x += 2)
      {
         uint32_t *q = base + x;
         uint32_t prev = 0;
         for (y = 0; y < height; y++, q += side)
         {
            uint32_t a = *q;
            uint32_t next = y + 1 < height ? q[side] :
                  (q[side] >> 24) | ((q[side + 1] >> 24) << 16);
            uint32_t sum = (prev + next) * weight + a * centre + 0x00800080u;
            q[0] = (sum << 16) | 0xffffffu;
            q[1] = sum | 0xffffffu;
            prev = a;
         }
      }
   }
}

void menu_system_finish_mask(uint32_t *pixels, unsigned id)
{
   if (id == MENU_PLATFORM_C128 || id == MENU_PLATFORM_GENESIS
         || id == MENU_PLATFORM_XBOX || id == MENU_PLATFORM_X360
         || id >= MENU_PLATFORM_COUNT)
   {
      size_t index = menu_mono_index(id);
      if (index < ARRAY_SIZE(xmb_mono_icons))
         menu_mono_finish(pixels, MENU_ART_SIZE,
               menu_mono_detail_for(xmb_mono_name(index)));
   }
}
