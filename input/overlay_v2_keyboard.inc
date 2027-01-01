/* SPDX-License-Identifier: GPL-3.0-or-later
 * Built-in keyboard artwork. Each pair is an x,y point on a hexadecimal
 * design grid. A space lifts the pen and q adds a quadratic control point.
 * Letters are 8 by 10 units. */
static const struct keyboard_glyph
{
   const char *path;
   char letter;
} keyboard_glyphs[] = {
   { "0A408A 2666", 'A' },
   { "000A5Aq8A88q855505 0050q8082q8555", 'B' },
   { "81q6040q0005q0A4Aq6A89", 'C' },
   { "000A3Aq8A85q803000", 'D' },
   { "80000A8A 0565", 'E' },
   { "80000A 0565", 'F' },
   { "81q6040q0005q0A4Aq7A898545", 'G' },
   { "000A 808A 0585", 'H' },
   { "1070 404A 1A7A", 'I' },
   { "208086q8A4Aq0A07", 'J' },
   { "000A 8007 348A", 'K' },
   { "000A8A", 'L' },
   { "0A0046808A", 'M' },
   { "0A008A80", 'N' },
   { "40q8085q8A4Aq0A05q0040", 'O' },
   { "0A0050q8083q865606", 'P' },
   { "40q8085q8A4Aq0A05q0040 568B", 'Q' },
   { "0A0050q8083q855505 458A", 'R' },
   { "81q6040q0002q042445q8688q8A4Aq1A09", 'S' },
   { "0080 404A", 'T' },
   { "0006q0A4Aq8A8680", 'U' },
   { "004A80", 'V' },
   { "002A446A80", 'W' },
   { "008A 800A", 'X' },
   { "004580 454A", 'Y' },
   { "00800A8A", 'Z' },
   { "40q8085q8A4Aq0A05q0040 4545", '0' },
   { "12404A 1A7A", '1' },
   { "02q0040q8083q85760A8A", '2' },
   { "008044q8487q8A4Aq1A09", '3' },
   { "6A600787", '4' },
   { "801005q2444q8487q8A4Aq1A09", '5' },
   { "70q0006q0A4Aq8A87q8444q1406", '6' },
   { "00802A", '7' },
   { "45q1512q1040q7072q7545q8588q8A4Aq0A08q0545", '8' },
   { "1Aq8A84q8040q0003q0646q7684", '9' }
};

/* Icons use a wider 14 by 10 grid. */
static const struct
{
   const char *name;
   const char *path;
} keyboard_icons[] = {
   { "PAUSE", "505A 909A" },
   { "RSHFT", "0A0040q6062q654505 356A B9B1 85B1E5" },
   { "KDIV", "25C5 7171 7979" }, { "KMUL", "31B9 B139" },
   { "KSUB", "25C5" }, { "KADD", "25C5 707A" },
   { "LEFT",  "D515 511559" }, { "RIGHT", "15D5 91D599" },
   { "UP",    "7971 3571B5" }, { "DOWN",  "7179 3579B5" },
   { "BS",    "0550D0E1E9DA5A05 63A7 A367" },
   { "RET",   "D1D4qD6B616 52165A" },
   { "SH",    "1670D6A6AA4A4616" },
   { "CAP",   "1670D6A6A7474616 4AAA" },
   { "TAB",   "05A5 61A569 D0DA" },
   { "HIDE",  "0110D0E1E5D6160501 2222 5252 8282 B2B2 44A4 587AA8" },
   { "SPACE", "2428C8C4" },
   { "QUO",   "7174" }, { "COM", "7778q796A" }, { "DOT", "7879" },
   { "SL",    "4AA0" }, { "DIV", "4AA0" }, { "BSL", "40AA" },
   { "TIL",   "5193" }, { "SEM", "7273 77886A" },
   { "LB",    "90505A9A" }, { "RB", "50909A5A" },
   { "EQ",    "33B3 37B7" }, { "SUB", "35B5" },
   { "ADD",   "25C5 707A" }, { "MUL", "7179 33B7 B337" }
};

/* US number row, indexed by the unshifted digit. Keypad digits
 * use the plain legend even when Shift is held. */
static const char *const keyboard_shift_digits[] = {
   "30qA53A", "5056 595A",
   "7367q2735q3373 67qA8A4qA050q0005q0A5Aq7A99",
   "402A 806A 1393 0787",
   "82q6113q0455qA687q7918 505A",
   "901A 20q0002q0424q4442q4020 86q6668q6A8AqAAA8qA686",
   "155095", "A943q0160qA264q075Aq8885",
   "505A 1288 8218", "70q057A"
};

/* Lowercase letters share the capitals' baseline, with descenders
 * extending three grid units below it. */
static const char *const keyboard_lower[] = {
   "838A 87q8343q0307q0A4Aq8A87",
   "000A 07q0343q8387q8A4Aq0A07",
   "84q6343q0307q0A4Aq6A89",
   "808A 87q8343q0307q0A4Aq8A87",
   "0686q8343q0307q0A4Aq6A89",
   "80q30343A 0464",
   "838Aq8D4Dq2D1C 87q8343q0307q0A4Aq8A87",
   "000A 07q0343q83878A",
   "4040 24444A 2A6A",
   "6060 336368q6B3Bq1B0A",
   "000A 8308 468A",
   "204048q4A6A",
   "030A 06q0333q43464A 46q4363q83868A",
   "030A 06q0343q83868A",
   "43q8387q8A4Aq0A07q0343",
   "030D 07q0343q8387q8A4Aq0A07",
   "838D 87q8343q0307q0A4Aq8A87",
   "131A 17q1363q7384",
   "84q6343q0305q0546q8888q8A4Aq2A09",
   "3038q3A6Aq7A89 0373",
   "0307q0A4Aq8A8783 878A",
   "034A83", "032A466A83", "038A 830A",
   "034A 834Aq2D0D", "03830A8A"
};

/* Shifted punctuation on the main and function pages. */
static const struct
{
   const char *name;
   const char *path;
} keyboard_shift_icons[] = {
   { "COM", "A125A9" }, { "DOT", "41C549" },
   { "QUO", "5154 9194" }, { "SL", "32q3070qB0B3qB47577 797A" },
   { "TIL", "26q4256qA8C4" }, { "SUB", "2ACA" },
   { "EQ", "25C5 707A" }, { "LB", "A0q606365q6567q6AAA 3565" },
   { "RB", "40q808385q8587q8A4A 85B5" },
   { "BSL", "707A" }, { "SEM", "7273 7778" }
};

static unsigned keyboard_coordinate(char c)
{
   return c <= '9' ? c - '0' : c - 'A' + 10;
}

/* Blend just the pixels under each round-ended stroke. */
static void keyboard_segment(struct texture_image *image, float x, float y,
      float u, float v, float radius, uint32_t ink)
{
   float dx = u - x, dy = v - y;
   float len = dx*dx + dy*dy;
   int x0 = (int)((x < u ? x : u) - radius - 1);
   int y0 = (int)((y < v ? y : v) - radius - 1);
   int x1 = (int)((x > u ? x : u) + radius + 1);
   int y1 = (int)((y > v ? y : v) + radius + 1);
   int i, j;
   for (j = y0 < 0 ? 0 : y0; j <= y1 && j < (int)image->height; j++)
      for (i = x0 < 0 ? 0 : x0; i <= x1 && i < (int)image->width; i++)
      {
         float a = i + 0.5f - x, b = j + 0.5f - y;
         float t = len ? overlay_cap_unit((a*dx + b*dy)/len) : 0;
         uint32_t *p = image->pixels + j*image->width + i;
         a -= t*dx;
         b -= t*dy;
         {
            unsigned coverage = (unsigned)(256 *
                  overlay_cap_unit(radius + 0.5f - sqrtf(a*a + b*b)));
            unsigned alpha = *p >> 24;
            *p = overlay_art_tint(*p, ink, coverage);
            /* On translucent caps the stroke still reaches full opacity. */
            if (alpha && alpha < 255)
               *p += (((255u - alpha) * coverage) >> 8) << 24;
         }
      }
}

static void keyboard_stroke(struct texture_image *image, const char *path,
      float left, float top, float unit, float stretch, float radius, uint32_t ink)
{
   float x = 0, y = 0;
   bool move = true;
   while (*path)
   {
      float u, v;
      if (*path == ' ')
      {
         move = true;
         path++;
         continue;
      }
      {
         bool curve = *path == 'q';
         unsigned step, steps = curve ? 8 : 1;
         float ox = x, oy = y, cx = 0, cy = 0;
         if (curve)
         {
            path++;
            cx = left + unit * keyboard_coordinate(*path++);
            cy = top + unit * stretch * keyboard_coordinate(*path++);
         }
         u = left + unit * keyboard_coordinate(*path++);
         v = top + unit * stretch * keyboard_coordinate(*path++);
         for (step = 1; step <= steps; step++)
         {
            float t = (float)step / steps;
            float a = curve ? (1-t)*(1-t)*ox + 2*t*(1-t)*cx + t*t*u : u;
            float b = curve ? (1-t)*(1-t)*oy + 2*t*(1-t)*cy + t*t*v : v;
            if (!move)
               keyboard_segment(image, x, y, a, b, radius, ink);
            x = a;
            y = b;
         }
      }
      move = false;
   }
}

static uint32_t keyboard_rgb(uint32_t color, bool rgba)
{
   return rgba ? (color >> 16) | (color & 0xff00) | ((color & 255) << 16) : color;
}

struct keyboard_palette
{
   uint32_t letter, control, enter, escape, page, function_group, operation, num;
   uint32_t letter_ink, control_ink, symbol;
};

static const struct keyboard_palette keyboard_palettes[OVERLAY_KEYBOARD_THEME_COUNT] = {
   { 0xeeeae0, 0x344256, 0x087977, 0xc54330, 0x225d72, 0x455b76, 0x235970, 0x745a37,
     0x172333, 0xffffff, 0x235c71 },
   { 0x293345, 0x151d2b, 0x006e65, 0x992d49, 0x414477, 0x333e59, 0x254466, 0x624329,
     0xf3f7ff, 0xd5e1fa, 0x8ce5ff },
   { 0xf9fcff, 0xc0cfe2, 0x83dfca, 0xffb7ac, 0xa2c8fa, 0xdbe7f6, 0xaddce9, 0xffda93,
     0x14283f, 0x13263e, 0x16568a },
   { 0x132437, 0x081324, 0x006556, 0x89263b, 0x2a4663, 0x283b53, 0x13485d, 0x613e1d,
     0xffffff, 0xffffff, 0x9ff5ff }
};

static bool overlay_keyboard_render(struct texture_image *image, const char *name,
      unsigned width, unsigned height, uint32_t *tile, bool paired, bool upper,
      unsigned theme)
{
   const struct keyboard_palette *palette = &keyboard_palettes[theme];
   bool translucent = theme == OVERLAY_KEYBOARD_TRANSLUCENT;
   bool bright;
   const char *icon = NULL;
   const char *shift = NULL;
   const char *glyphs[5];
   unsigned row, col, span, n, i;
   uint32_t base, ink;
   bool light, enter, keypad_five;
   float unit, radius, length, left, stretch;
   if (*name < '1' || *name > '3' || name[1] != '/')
      return false;
   span = *name - '0';
   name += 2;
   keypad_five = !strcmp(name, "pad/5");
   if (keypad_five)
      name += 4;
   if (!strncmp(name, "shift/", 6))
   {
      name += 6;
      if (*name < '0' || *name > '9' || name[1])
         return false;
      shift = keyboard_shift_digits[*name - '0'];
   }
   n = (unsigned)strlen(name);
   if (!n || n > ARRAY_SIZE(glyphs))
      return false;
   for (i = 0; i < ARRAY_SIZE(keyboard_icons); i++)
      if (!strcmp(name, keyboard_icons[i].name))
      {
         icon = keyboard_icons[i].path;
         break;
      }
   if (!icon)
      for (i = 0; i < n; i++)
      {
         unsigned j;
         for (j = 0; j < ARRAY_SIZE(keyboard_glyphs); j++)
            if (keyboard_glyphs[j].letter == name[i])
               break;
         if (j == ARRAY_SIZE(keyboard_glyphs))
            return false;
         glyphs[i] = keyboard_glyphs[j].path;
      }
   if (paired)
   {
      if (span != 1)
         return false;
      if (shift)
      {
         if (upper)
         {
            icon = shift;
            shift = NULL;
         }
      }
      else if (n == 1 && *name >= 'A' && *name <= 'Z')
      {
         if (!upper)
            glyphs[0] = keyboard_lower[*name - 'A'];
      }
      else
      {
         for (i = 0; i < ARRAY_SIZE(keyboard_shift_icons); i++)
            if (!strcmp(name, keyboard_shift_icons[i].name))
               break;
         if (i == ARRAY_SIZE(keyboard_shift_icons))
            return false;
         if (upper)
            icon = keyboard_shift_icons[i].path;
      }
   }
   if (!width)
   {
      width = 128 * span;
      height = 128;
   }
   image->pixels = tile ? tile : (uint32_t*)malloc(width * height * sizeof(uint32_t));
   if (!image->pixels)
      return false;
   image->width = width;
   image->height = height;
   image->pix10 = false;
   enter = !strcmp(name, "RET");
   light = n == 1 || !strcmp(name, "SPACE") || !strcmp(name, "COM")
         || !strcmp(name, "DOT") || !strcmp(name, "QUO") || !strcmp(name, "SL");
   bright = theme == OVERLAY_KEYBOARD_LIGHT || (theme == OVERLAY_KEYBOARD_CLASSIC && light);
   base = light ? palette->letter : enter ? palette->enter
         : !strcmp(name, "ESC") ? palette->escape
         : !strcmp(name, "FN") || !strcmp(name, "ABC") ? palette->page : palette->control;
   /* Group the function strip in fours and separate keypad operations
    * from the punctuation keys that send different key codes. */
   if (n == 2 && *name == 'F' && name[1] >= '5' && name[1] <= '8')
      base = palette->function_group;
   else if (icon && *name == 'K')
      base = palette->operation;
   else if (!strcmp(name, "NUM"))
      base = palette->num;
   ink = keyboard_rgb(light ? palette->letter_ink : palette->control_ink, image->supports_rgba);
   base = keyboard_rgb(base, image->supports_rgba);
   /* Broad concave face over a recessed skirt. Measure the two side
    * bevels in single-key units even on Return and Space. */
   for (row = 0; row < height; row++)
   {
      float y = (row + 0.5f) / height - 0.5f;
      for (col = 0; col < width; col++)
      {
         float x = (col + 0.5f) / width - 0.5f;
         float side = (fabsf(x) - 0.5f) * span;
         float shell = overlay_cap_box(side + 0.012f, fabsf(y) - 0.488f, 0.13f);
         float face = overlay_cap_box(side + 0.048f, fabsf(y + 0.041f) - 0.402f, 0.103f);
         float edge = overlay_cap_unit(0.5f - shell * height);
         float top = overlay_cap_unit(0.5f - face * height);
         float rim = overlay_cap_band(face + 0.015f, 35);
         float lip = overlay_cap_band(shell + 0.033f, 38);
         float bowl = overlay_cap_unit(4.0f*x*x + 4.0f*(y + 0.04f)*(y + 0.04f));
         float glow = (bright ? -0.035f : -0.08f) + 0.18f*y + 0.32f*y*y
               + bowl*(bright ? 0.16f : 0.13f) + rim*(0.32f - y*0.52f);
         uint32_t cap = overlay_art_tint(base, glow > 0 ? 0xffffff : 0,
               (unsigned)(256*fabsf(glow)));
         float shade = 0.24f + 0.21f*y + 0.42f*overlay_cap_unit((shell + 0.024f)*50)
               + 0.16f*overlay_cap_band(face - 0.012f, 24) - 0.11f*lip;
         uint32_t skirt = overlay_art_tint(base, 0,
               (unsigned)(256*overlay_cap_unit(shade)));
         uint32_t rgb = overlay_art_tint(skirt, cap, (unsigned)(top*256));
         if (keypad_five || (n == 1 && (*name == 'F' || *name == 'J')))
         {
            float mark = overlay_cap_box(fabsf(x)-0.115f, fabsf(y-0.266f)-0.016f, 0.016f);
            rgb = overlay_art_tint(rgb, y < 0.266f ? 0xffffff : ink,
                  (unsigned)(overlay_cap_unit(0.5f - mark*height)*95));
         }
         if (translucent)
            edge *= 0.78f - 0.20f*top + 0.17f*rim;
         image->pixels[row*width + col] = edge > 0 ?
               rgb | ((uint32_t)(edge*255 + 0.5f) << 24) : 0;
      }
   }
   length = icon ? (paired && upper && n == 1 ? 10.0f : 14.0f) : 12.0f*n - 4;
   unit = height * (icon ? 0.035f : n == 1 ? 0.036f : 0.026f);
   if (unit*(length+3) > width * 0.72f)
      unit = width * 0.72f / (length + 3);
   stretch = icon ? 1.0f : n == 1 ? 1.08f : 1.24f;
   radius = unit * (n == 1 ? 0.78f : 0.94f);
   left = (width - length*unit)*0.5f;
   if (shift)
   {
      float symbol_unit = unit * 0.57f;
      keyboard_stroke(image, shift, width*0.74f - 5*symbol_unit,
            height*0.17f, symbol_unit, 1.0f, symbol_unit*0.73f,
            keyboard_rgb(palette->symbol, image->supports_rgba));
      left -= 0.12f*width;
   }
   if (icon)
      keyboard_stroke(image, icon, left, height*0.46f - 5*unit*stretch, unit, stretch, radius, ink);
   else
      for (i = 0; i < n; i++)
      {
         keyboard_stroke(image, glyphs[i], left + 12*i*unit,
               height*0.46f - 5*unit*stretch, unit, stretch, radius, ink);
      }
   return true;
}

/* Stack both states once. Switching legends only changes UV coordinates. */
bool input_overlay_v2_render_keyboard(struct texture_image *image,
      const char *name, bool paired, unsigned theme)
{
   uint32_t *pixels;
   struct texture_image face = {0};
   if (!image || !name || theme >= OVERLAY_KEYBOARD_THEME_COUNT)
      return false;
   if (!paired)
      return overlay_keyboard_render(image, name, 0, 0, NULL, false, false, theme);
   pixels = (uint32_t*)malloc(128 * 256 * sizeof(*pixels));
   face.supports_rgba = image->supports_rgba;
   if (!pixels || !overlay_keyboard_render(&face, name, 128, 128, pixels, true, false, theme)
         || !overlay_keyboard_render(&face, name, 128, 128, pixels + 128*128, true, true, theme))
   {
      free(pixels);
      return false;
   }
   image->pixels = pixels;
   image->width  = 128;
   image->height = 256;
   return true;
}
