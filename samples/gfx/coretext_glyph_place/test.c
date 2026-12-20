/* The CoreText rasterizer (gfx/drivers_font_renderer/coretext.c),
 * built against the in-tree Apple stub headers with the CoreGraphics
 * and CoreText calls it makes faked here.
 *
 * The fake CTLineDraw covers the glyph's outline box, plus one pixel of
 * antialiasing past it on every side, with exact area coverage. For
 * every glyph shape tried, at fractional bounds on both sides of the
 * pen and at several sizes, in A8 and A16:
 *  - nothing the antialiasing covers may fall outside the context
 *    (a cut glyph edge);
 *  - the outline must land where the font puts it, to the fraction of
 *    a pixel, using the glyph's dims and offsets the way a font
 *    renderer does (box top-left at pen + draw_offset);
 *  - nothing outside the cell is written, and the whole cell outside
 *    the glyph's box is clear;
 *  - a blank glyph draws nothing and the missing-glyph mark keeps
 *    the font size as its box and advance;
 *  - the font's bytes are borrowed: CoreGraphics reads the lent
 *    buffer under a hold on its owner that its release callback drops,
 *    and copies them only with no owner to hold; init() never frees
 *    what it was lent, failing or not;
 *  - built with CTFontDrawGlyphs (-DTARGET_OS_IPHONE=1), a glyph makes
 *    no string, attributed string or line; either way the gray color
 *    space is made once per face, not per glyph;
 *  - every glyph is drawn twice: into a context of its own, and into
 *    the one context bound over the whole atlas, clipped to its box.
 *    The two must come out byte for byte the same, and the bound one
 *    must make no context. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx/drivers_font_renderer/coretext.c"

#define AA_SPILL 1.0

/* CoreFoundation / CoreText / CoreGraphics stand-ins */
const CFBooleanRef kCFBooleanTrue = (CFBooleanRef)(void*)&kCFBooleanTrue;
const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks     = { 0 };
const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks = { 0 };
const CFStringRef kCTFontAttributeName =
   (CFStringRef)(void*)&kCTFontAttributeName;
const CFStringRef kCTForegroundColorFromContextAttributeName =
   (CFStringRef)(void*)&kCTForegroundColorFromContextAttributeName;
const CGAffineTransform CGAffineTransformIdentity = { 1, 0, 0, 1, 0, 0 };

static int fake_obj;
static int strings_made, spaces_made;
static int holds, drops, lend_declined;
static int owner_token;

void *font_driver_data_hold(void *owner)
{
   if (owner != (void*)&owner_token)
      return NULL;
   holds++;
   return (void*)&holds;
}
void font_driver_data_drop(void *hold)
{
   if (hold == (void*)&holds)
      drops++;
}
static const void *provider_data;
static void *provider_info;
static CGDataProviderReleaseDataCallback provider_release;
static CGRect fake_bounds;
static CGFloat fake_ascent;

struct CGContext
{
   uint8_t *data;
   size_t w, h, bits, pitch;
   double pen_x, pen_y;
   /* The clip, in context coordinates; the whole context without one */
   double clip_x0, clip_y0, clip_x1, clip_y1;
   int saved;
};
static int ctx_live, ctxs_made, draws;
static double spill_lost;
static double drawn_x, drawn_top;  /* outline left / top in the box */

void CFRelease(CFTypeRef p)
{
   if (p == (CFTypeRef)&provider_release && provider_release)
   {
      provider_release(provider_info, provider_data, 0);
      provider_release = NULL;
   }
}
CFTypeRef CFRetain(CFTypeRef p) { return p; }
CFStringRef CFStringCreateWithCharacters(CFAllocatorRef a,
      const UniChar *u, CFIndex n)
{ (void)a; (void)u; (void)n; strings_made++;
  return (CFStringRef)(void*)&fake_obj; }
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef a, const void **k,
      const void **v, CFIndex n, const CFDictionaryKeyCallBacks *kc,
      const CFDictionaryValueCallBacks *vc)
{
   (void)a; (void)k; (void)v; (void)n; (void)kc; (void)vc;
   return (CFDictionaryRef)(void*)&fake_obj;
}
CFAttributedStringRef CFAttributedStringCreate(CFAllocatorRef a,
      CFStringRef s, CFDictionaryRef d)
{ (void)a; (void)s; (void)d; return (CFAttributedStringRef)(void*)&fake_obj; }

CGDataProviderRef CGDataProviderCreateWithData(void *info,
      const void *data, size_t size, CGDataProviderReleaseDataCallback cb)
{
   (void)size;
   provider_info    = info;
   provider_data    = data;
   provider_release = cb;
   return (CGDataProviderRef)(void*)&provider_release;
}
CGFontRef CGFontCreateWithDataProvider(CGDataProviderRef p)
{ (void)p; return (CGFontRef)(void*)&fake_obj; }
CTFontRef CTFontCreateWithGraphicsFont(CGFontRef f, CGFloat s,
      const CGAffineTransform *m, void *d)
{ (void)f; (void)s; (void)m; (void)d; return (CTFontRef)(void*)&fake_obj; }
bool CTFontGetGlyphsForCharacters(CTFontRef f, const UniChar *u,
      CGGlyph *g, CFIndex n)
{ (void)f; (void)n; g[0] = (CGGlyph)u[0]; return true; }
CGRect CTFontGetBoundingRectsForGlyphs(CTFontRef f, CTFontOrientation o,
      const CGGlyph *g, CGRect *r, CFIndex n)
{ (void)f; (void)o; (void)g; (void)n; *r = fake_bounds; return *r; }
double CTFontGetAdvancesForGlyphs(CTFontRef f, CTFontOrientation o,
      const CGGlyph *g, CGSize *adv, CFIndex n)
{
   (void)f; (void)o; (void)g; (void)n;
   adv->width  = fake_bounds.size.width + 1.0;
   adv->height = 0;
   return adv->width;
}
CGFloat CTFontGetAscent(CTFontRef f)  { (void)f; return fake_ascent; }
CGFloat CTFontGetDescent(CTFontRef f) { (void)f; return fake_ascent / 4; }
CGFloat CTFontGetLeading(CTFontRef f) { (void)f; return 0; }
CGColorSpaceRef CGColorSpaceCreateDeviceGray(void)
{ spaces_made++; return (CGColorSpaceRef)(void*)&fake_obj; }
void CGColorSpaceRelease(CGColorSpaceRef c) { (void)c; }

CGContextRef CGBitmapContextCreate(void *data, size_t w, size_t h,
      size_t bits, size_t pitch, CGColorSpaceRef cs, uint32_t info)
{
   struct CGContext *c;
   (void)cs; (void)info;
   if (!w || !h || !(c = (struct CGContext*)calloc(1, sizeof(*c))))
      return NULL;
   c->data    = (uint8_t*)data;
   c->w       = w;
   c->h       = h;
   c->bits    = bits;
   c->pitch   = pitch;
   c->clip_x1 = (double)w;
   c->clip_y1 = (double)h;
   ctx_live++;
   ctxs_made++;
   return c;
}
void CGContextRelease(CGContextRef c) { ctx_live--; free(c); }
void CGContextSaveGState(CGContextRef c) { c->saved++; }
void CGContextRestoreGState(CGContextRef c)
{
   c->saved--;
   c->clip_x0 = c->clip_y0 = 0;
   c->clip_x1 = (double)c->w;
   c->clip_y1 = (double)c->h;
}
void CGContextClipToRect(CGContextRef c, CGRect r)
{
   if (r.origin.x > c->clip_x0) c->clip_x0 = r.origin.x;
   if (r.origin.y > c->clip_y0) c->clip_y0 = r.origin.y;
   if (r.origin.x + r.size.width  < c->clip_x1)
      c->clip_x1 = r.origin.x + r.size.width;
   if (r.origin.y + r.size.height < c->clip_y1)
      c->clip_y1 = r.origin.y + r.size.height;
}
void CGContextSetGrayFillColor(CGContextRef c, CGFloat g, CGFloat a)
{ (void)c; (void)g; (void)a; }
void CGContextSetTextMatrix(CGContextRef c, CGAffineTransform m)
{ (void)c; (void)m; }
void CGContextSetTextPosition(CGContextRef c, CGFloat x, CGFloat y)
{ c->pen_x = x; c->pen_y = y; }
CTLineRef CTLineCreateWithAttributedString(CFAttributedStringRef s)
{ (void)s; return (CTLineRef)(void*)&fake_obj; }

static double overlap(double a0, double a1, double b0, double b1)
{
   double lo = a0 > b0 ? a0 : b0;
   double hi = a1 < b1 ? a1 : b1;
   return hi > lo ? hi - lo : 0.0;
}

/* The outline box and its antialiased fringe, in context coordinates
 * (y up, row 0 of memory the top), clipped to the clip as CoreGraphics
 * clips; what the clip removes is counted. Where the outline landed is
 * kept relative to the clip's bottom left: the glyph's box. */
static void fake_draw(CGContextRef c)
{
   size_t x, y;
   /* Worked relative to the clip's (whole-pixel) corner, so the same
    * glyph comes out to the same bits wherever its box is */
   double ox    = c->clip_x0, oy = c->clip_y0;
   double cw    = c->clip_x1 - ox, ch = c->clip_y1 - oy;
   double x0    = (c->pen_x - ox) + fake_bounds.origin.x;
   double y0    = (c->pen_y - oy) + fake_bounds.origin.y;
   double x1    = x0 + fake_bounds.size.width;
   double y1    = y0 + fake_bounds.size.height;
   double fx0   = x0 - AA_SPILL, fx1 = x1 + AA_SPILL;
   double fy0   = y0 - AA_SPILL, fy1 = y1 + AA_SPILL;
   double total = (fx1 - fx0) * (fy1 - fy0);
   double kept  = overlap(fx0, fx1, 0, cw) * overlap(fy0, fy1, 0, ch);

   draws++;
   drawn_x    = x0;
   drawn_top  = y1;
   spill_lost += total - kept;

   for (y = 0; y < c->h; y++)
   {
      uint8_t *row = c->data + (c->h - 1 - y) * c->pitch;
      double   ry  = (double)y - oy;
      for (x = 0; x < c->w; x++)
      {
         double rx  = (double)x - ox;
         double cov = overlap(fx0, fx1, rx, rx + 1)
                    * overlap(fy0, fy1, ry, ry + 1)
                    * overlap(0, cw, rx, rx + 1)
                    * overlap(0, ch, ry, ry + 1);
         if (cov <= 0)
            continue;
         if (c->bits == 16)
            ((uint16_t*)(void*)row)[x] = (uint16_t)(cov * 65535.0 + 0.5);
         else
            row[x] = (uint8_t)(cov * 255.0 + 0.5);
      }
   }
}

void CTLineDraw(CTLineRef l, CGContextRef c)
{
   (void)l;
   fake_draw(c);
}

void CTFontDrawGlyphs(CTFontRef f, const CGGlyph *g, const CGPoint *pos,
      size_t n, CGContextRef c)
{
   (void)f; (void)g; (void)n;
   c->pen_x = pos->x;
   c->pen_y = pos->y;
   fake_draw(c);
}

static int failures;
#define CHECK(cond, what) do { if (!(cond)) { failures++; \
   printf("FAIL  size %g bounds (%g,%g %gx%g) fmt %d: %s\n", size, \
      fake_bounds.origin.x, fake_bounds.origin.y, \
      fake_bounds.size.width, fake_bounds.size.height, fmt, what); } } while (0)

#define CANARY 0xA5
#define MARGIN 8

/* @oversize: the glyph cannot fit the cell, so only where it writes is
 * judged */
static void run_one(void *face, double size, int fmt, unsigned code,
      int oversize)
{
   struct font_glyph g;
   unsigned cell   = font_rasterizer_ct_cell_dims(face);
   unsigned cw     = VIDEO_SCALE_W(cell), ch = VIDEO_SCALE_H(cell);
   size_t   esz    = fmt == FONT_ATLAS_FORMAT_A16 ? 2 : 1;
   unsigned pitch  = cw + 2 * MARGIN;      /* in elements */
   unsigned rows   = ch + 2 * MARGIN;
   size_t   bytes  = (size_t)pitch * rows * esz;
   uint8_t *atlas  = (uint8_t*)malloc(bytes);
   uint8_t *alone  = (uint8_t*)malloc(bytes);
   uint8_t *cellp  = atlas + ((size_t)MARGIN * pitch + MARGIN) * esz;
   unsigned gi     = code ? font_rasterizer_ct_glyph_index(face, code) : 0;
   unsigned x, y, bw, bh;
   struct font_glyph g_alone;
   int ok, alone_draws;

   /* Into a context of the glyph's own: no atlas bound */
   font_rasterizer_ct_atlas_bind(face, NULL, 0,
         (enum font_atlas_format)fmt);
   memset(atlas, CANARY, bytes);
   memset(&g_alone, 0, sizeof(g_alone));
   draws = 0;
   ok    = font_rasterizer_ct_render_glyph(face, code, gi, cellp, pitch,
         cell, (enum font_atlas_format)fmt, &g_alone);
   CHECK(ok, "render into a context of its own failed");
   CHECK(!ctx_live, "a glyph's own context left open");
   alone_draws = draws;
   memcpy(alone, atlas, bytes);

   /* Into the atlas's context */
   font_rasterizer_ct_atlas_bind(face, atlas,
         VIDEO_SCALE_PACK(pitch, rows), (enum font_atlas_format)fmt);
   CHECK(ctx_live == 1, "no context made for the atlas");
   memset(atlas, CANARY, bytes);
   memset(&g, 0, sizeof(g));
   spill_lost = 0;
   draws      = 0;
   ctxs_made  = 0;

   ok = font_rasterizer_ct_render_glyph(face, code, gi, cellp, pitch,
         cell, (enum font_atlas_format)fmt, &g);
   CHECK(ok, "render failed");
   CHECK(ctxs_made == 0, "a context made for a glyph with an atlas bound");
   CHECK(ctx_live == 1, "the atlas's context let go");
   CHECK(draws == alone_draws, "drawn a different number of times");
   CHECK(!memcmp(alone, atlas, bytes)
         && !memcmp(&g, &g_alone, sizeof(g)),
         "the atlas's context drew differently from the glyph's own");
   bw = VIDEO_SCALE_W(g.dims);
   bh = VIDEO_SCALE_H(g.dims);
   CHECK(bw <= cw && bh <= ch, "box larger than the cell");

   /* Nothing outside the cell; nothing inside it but the box */
   for (y = 0; y < rows; y++)
      for (x = 0; x < pitch; x++)
      {
         size_t   at   = ((size_t)y * pitch + x) * esz;
         int      in_c = y >= MARGIN && y < MARGIN + ch
                      && x >= MARGIN && x < MARGIN + cw;
         int      in_b = y >= MARGIN && y < MARGIN + bh
                      && x >= MARGIN && x < MARGIN + bw;
         unsigned v    = atlas[at] | (esz == 2 ? atlas[at + 1] : 0);
         if (!in_c && (atlas[at] != CANARY
                  || (esz == 2 && atlas[at + 1] != CANARY)))
         {
            CHECK(0, "wrote outside the cell");
            y = rows;
            break;
         }
         if (in_c && !in_b && v)
         {
            CHECK(0, "cell not clear outside the glyph's box");
            y = rows;
            break;
         }
      }

   if (!gi)
   {
      unsigned s = (unsigned)(size > 127 ? 127 : size);
      CHECK(g.dims == VIDEO_SCALE_PACK(s, s), "missing mark box changed");
      CHECK(g.advance_x == (int)s, "missing mark advance changed");
      CHECK(g.draw_offset_x == 0
            && g.draw_offset_y == (int)floor(-(float)fake_ascent),
            "missing mark moved");
   }
   else if (fake_bounds.size.width <= 0 || fake_bounds.size.height <= 0)
   {
      CHECK(g.dims == 0, "blank glyph has a box");
      CHECK(ctxs_made == 0 && draws == 0, "blank glyph was drawn");
   }
   else if (!oversize)
   {
      double sx, sy;
      CHECK(draws == 1, "glyph not drawn");
      CHECK(spill_lost < 1e-9, "antialiased edge cut off");
      /* The box's top left is at pen + draw_offset; y down from the
       * baseline. The outline must be where the font put it. */
      sx = (double)g.draw_offset_x + drawn_x;
      sy = (double)g.draw_offset_y + ((double)bh - drawn_top);
      CHECK(fabs(sx - fake_bounds.origin.x) < 1e-9, "outline moved in x");
      CHECK(fabs(sy + fake_bounds.origin.y + fake_bounds.size.height)
            < 1e-9, "outline moved in y");
   }
   /* Let go of the atlas before its buffer goes */
   font_rasterizer_ct_atlas_bind(face, NULL, 0,
         (enum font_atlas_format)fmt);
   free(alone);
   free(atlas);
}

/* No font bytes or Apple objects. Exercise the real stroke renderer with
 * a non-tight pitch and guard samples on all four sides of the cell. */
static void check_strokes(void)
{
   static const unsigned samples[] = {
      'A', 'g', 0x3a9, 0x416, 0x5d0, 0x627, 0xe01, 0xe48,
      0x30a2, 0x4e00, 0xac00, 0xd7a3, 0x1d60b
   };
   static const double size = 24;
   uint16_t storage[30 * 30];
   struct font_glyph glyph;
   unsigned fmt, i, face_index = 0;
   const char * const *paths = font_renderer_ct_get_default_fonts(
         NULL, &face_index);
   ct_face_t *face = (ct_face_t*)font_rasterizer_ct_init(
         NULL, 0, NULL, 0, (float)size);

   fmt = 0;
   CHECK(paths && paths[0] && !*paths[0], "no file-free default");
   CHECK(!font_renderer_ct_get_default_fonts("custom.ttf", &face_index),
         "custom path replaced");
   CHECK(face && !face->font_face && face->strokes, "no built-in face");
   if (!face)
      return;
   CHECK(!font_rasterizer_ct_glyph_index(face, 0xd800), "surrogate");
   CHECK(!font_rasterizer_ct_glyph_index(face, 0x110000), "invalid scalar");
   for (fmt = 0; fmt < 2; fmt++)
   {
      enum font_atlas_format format = fmt
         ? FONT_ATLAS_FORMAT_A16 : FONT_ATLAS_FORMAT_A8;
      unsigned step = fmt ? 2 : 1;
      uint8_t *base = (uint8_t*)storage;
      font_rasterizer_ct_atlas_bind(face, base, VIDEO_SCALE_PACK(30, 30),
            format);
      CHECK(!face->atlas_ctx, "built-in face created a graphics context");
      for (i = 0; i <= sizeof(samples) / sizeof(samples[0]); i++)
      {
         unsigned cp = i ? samples[i - 1] : ' ';
         unsigned gi = font_rasterizer_ct_glyph_index(face, cp);
         unsigned j, ink = 0;
         memset(storage, 0xa5, sizeof(storage));
         CHECK(gi, "missing built-in glyph");
         CHECK(font_rasterizer_ct_render_glyph(face, cp, gi, base + 31 * step,
               30, face->cell_dims, format, &glyph), "stroke failed");
         for (j = 0; j < 900; j++)
         {
            unsigned pixel = fmt ? storage[j] : base[j];
            if (j % 30 == 0 || j % 30 == 29 || j < 30 || j >= 870)
            {
               CHECK(pixel == (fmt ? 0xa5a5u : 0xa5u), "outside cell");
            }
            else
               ink |= pixel;
         }
         CHECK(i ? ink != 0 : ink == 0, "wrong ink coverage");
         CHECK(cp == 0xe48 ? !glyph.advance_x : glyph.advance_x > 0,
               "wrong advance");
      }
   }
   font_rasterizer_ct_free(face);
}

int main(void)
{
   static const double sizes[]   = { 9, 16, 24, 48, 127, 200 };
   static const double ascents[] = { 0.77, 1.005, 0.93 };
   static const double origins[] = { -1.37, -0.5, 0, 0.25, 0.6, 1.0, 2.9 };
   static const double extents[] = { 0.3, 0.55, 0.8, 1.0 };
   unsigned si, ai, ox, oy, ex, fmt;

   check_strokes();
   for (si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++)
      for (ai = 0; ai < sizeof(ascents) / sizeof(ascents[0]); ai++)
         for (fmt = 0; fmt < 2; fmt++)
   {
      double size = sizes[si];
      uint8_t *bytes = (uint8_t*)malloc(4);
      void *face;

      /* No owner every other face: CoreGraphics gets a copy */
      lend_declined = (int)((si + ai + fmt) & 1);
      holds = drops = 0;
      fake_ascent = ascents[ai] * size;
      face = font_rasterizer_ct_init(bytes, 4,
            lend_declined ? NULL : (void*)&owner_token, 0, (float)size);
      if (!face)
      {
         failures++;
         printf("FAIL  init at size %g\n", size);
         free(bytes);
         continue;
      }
      if (lend_declined ? (holds != 0 || provider_data == bytes)
                        : (holds != 1 || provider_data != bytes))
      {
         failures++;
         printf("FAIL  size %g: bytes not %s\n", size,
               lend_declined ? "copied" : "borrowed");
      }
      strings_made = spaces_made = 0;

      for (ox = 0; ox < sizeof(origins) / sizeof(origins[0]); ox++)
         for (oy = 0; oy < sizeof(origins) / sizeof(origins[0]); oy++)
            for (ex = 0; ex < sizeof(extents) / sizeof(extents[0]); ex++)
            {
               double s = size > 127 ? 127 : size;
               fake_bounds.origin.x    = origins[ox] * s / 10;
               fake_bounds.origin.y    = origins[oy] * s / 10 - s * 0.2;
               fake_bounds.size.width  = extents[ex] * s * 0.7 + 0.37;
               fake_bounds.size.height = extents[ex] * s * 0.95 + 0.41;
               run_one(face, size, (int)fmt, 'o', 0);
            }

      /* A glyph larger than the cell: clipped, but inside the cell */
      fake_bounds.origin.x    = -3.3;
      fake_bounds.origin.y    = -5.1;
      fake_bounds.size.width  = size * 2;
      fake_bounds.size.height = size * 2;
      run_one(face, size, (int)fmt, 'W', 1);

      fake_bounds.origin.x = fake_bounds.origin.y = 0;
      fake_bounds.size.width = fake_bounds.size.height = 0;
      run_one(face, size, (int)fmt, ' ', 0);
      run_one(face, size, (int)fmt, 0, 0);

#ifdef CT_DRAW_GLYPHS
      if (strings_made)
      {
         failures++;
         printf("FAIL  size %g: %d strings made for glyphs\n", size,
               strings_made);
      }
#endif
      if (spaces_made > (fmt ? 1 : 0))
      {
         failures++;
         printf("FAIL  size %g: %d color spaces for one face\n", size,
               spaces_made);
      }

      font_rasterizer_ct_free(face);
      /* CoreGraphics' stand-in lets go of the bytes with the provider,
       * inside init(): the hold has been dropped, once */
      if (drops != holds)
      {
         failures++;
         printf("FAIL  size %g: %d holds, %d dropped\n", size, holds,
               drops);
      }
      free(bytes);
   }

   /* init() failing never frees the bytes it was lent */
   {
      uint8_t *bytes = (uint8_t*)malloc(4);
      double   size  = 0.5;
      lend_declined  = 0;
      holds = drops  = 0;
      if (font_rasterizer_ct_init(bytes, 4, (void*)&owner_token, 0,
               (float)size)
            || holds != drops)
      {
         failures++;
         printf("FAIL  a failed init kept a hold or a face\n");
      }
      free(bytes);
   }

   if (failures)
   {
      printf("%d failures\n", failures);
      return 1;
   }
   printf("ok    CoreText glyph placement, padding and cell bounds\n");
   return 0;
}
