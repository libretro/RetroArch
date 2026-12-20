/* Exercise font_renderer_create_default() itself, with the real stb
 * renderer, since that is where the read/ownership handoff lives. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include "gfx/font_driver.h"

int read_should_fail  = 0;
extern const char *last_read_path;
extern unsigned test_font_reads;

#if defined(HAVE_FREETYPE) && defined(HAVE_FONTCONFIG)
const char *get_user_language_iso639_1(bool limit)
{
   (void)limit;
   return "en";
}
#endif

static int fails = 0;
#define CHECK(c,m) do { if(!(c)) { printf("  FAIL: %s\n", m); fails++; } } while (0)

static const font_renderer_driver_t *bloom_driver;
static enum font_atlas_format bloom_format;

static void *bloom_init(void *data, const char *path, float size, bool threaded)
{
   void *handle = NULL;
   (void)data;
   (void)threaded;
   if (!font_renderer_create_default(&bloom_driver, &handle, path,
            (unsigned)size, bloom_format))
      return NULL;
   return handle;
}

static void bloom_free(void *data, bool threaded)
{
   (void)threaded;
   bloom_driver->free(data);
}

static const font_renderer_t bloom_backend = {
   bloom_init, bloom_free, NULL, "bloom-test", NULL, NULL, NULL, NULL, NULL
};

static unsigned unsupported_frees;
static void *unsupported_init(void *data, const char *path, float size, bool threaded)
{
   (void)data; (void)path; (void)size; (void)threaded;
   return malloc(1);
}
static void unsupported_free(void *data, bool threaded)
{
   (void)threaded;
   unsupported_frees++;
   free(data);
}
static const font_renderer_t unsupported_backend = {
   unsupported_init, unsupported_free, NULL, "no-cache", NULL, NULL, NULL, NULL, NULL
};

static unsigned coverage(const struct font_atlas *at, unsigned x, unsigned y)
{
   size_t offset = (size_t)y * at->width + x;
   return at->format == FONT_ATLAS_FORMAT_A16
      ? ((const uint16_t*)(const void*)at->buffer)[offset] : at->buffer[offset];
}

static void test_bloom(void)
{
   unsigned format;
   int saved_read_failure = read_should_fail;
   read_should_fail = 1;
   CHECK(!font_driver_init_first_bloom(NULL, NULL, 48, false, false, &unsupported_backend)
         && unsupported_frees == 1, "unsupported bloom releases its renderer state");
   for (format = 0; format < 2; format++)
   {
      font_data_t *core, *bloom, *later;
      struct font_glyph cg, bg, lg;
      struct font_atlas *at;
      unsigned x, y, distinct = 0, maximum = 0, jump = 0;
      unsigned seen[256] = {0};
      bloom_format = format ? FONT_ATLAS_FORMAT_A16 : FONT_ATLAS_FORMAT_A8;
      core = font_driver_init_first(NULL, NULL, 48, false, false, &bloom_backend);
      bloom = font_driver_init_first_bloom(NULL, "/mock/original.ttf", 48, false, false, &bloom_backend);
      later = font_driver_init_first(NULL, NULL, 48, false, false, &bloom_backend);
      CHECK(core && bloom && later, "create independent crisp and soft font instances");
      if (!core || !bloom || !later)
      {
         font_driver_free(core); font_driver_free(bloom); font_driver_free(later);
         continue;
      }
      cg = *bloom_driver->get_glyph(core->renderer_data, 'A');
      bg = *bloom_driver->get_glyph(bloom->renderer_data, 'A');
      lg = *bloom_driver->get_glyph(later->renderer_data, 'A');
      CHECK(cg.dims == lg.dims && !later->bloom && bloom->bloom,
            "bloom creation does not change subsequent ordinary fonts");
      CHECK(cg.advance_x == bg.advance_x && cg.advance_y == bg.advance_y,
            "soft and crisp glyphs retain identical text layout");
      CHECK((int)VIDEO_SCALE_W(bg.dims) - (int)VIDEO_SCALE_W(cg.dims)
                  == 2 * (cg.draw_offset_x - bg.draw_offset_x)
            && (int)VIDEO_SCALE_H(bg.dims) - (int)VIDEO_SCALE_H(cg.dims)
                  == 2 * (cg.draw_offset_y - bg.draw_offset_y),
            "blur padding preserves the glyph origin on both axes");
      font_driver_set_language_font(bloom, "/mock/pkg", "/mock/bloom.ttf");
      CHECK(font_driver_reload_fonts() == 1 && bloom->bloom,
            "font reload retains the bloom creation mode");
      CHECK(bloom_driver->get_glyph(bloom->renderer_data, 'A')->dims == bg.dims,
            "reloaded bloom keeps its expanded soft coverage");
      bg = *bloom_driver->get_glyph(bloom->renderer_data, 'A');
      at = bloom_driver->get_atlas(bloom->renderer_data);
      for (y = 0; y < VIDEO_SCALE_H(bg.dims); y++)
         for (x = 0; x < VIDEO_SCALE_W(bg.dims); x++)
         {
            unsigned px = VIDEO_SCALE_W(bg.atlas_pos) + x;
            unsigned py = VIDEO_SCALE_H(bg.atlas_pos) + y;
            unsigned value = coverage(at, px, py);
            unsigned next = x + 1 < VIDEO_SCALE_W(bg.dims) ? coverage(at, px + 1, py) : value;
            unsigned delta = value > next ? value - next : next - value;
            maximum = value > maximum ? value : maximum;
            jump = delta > jump ? delta : jump;
            seen[format ? value >> 8 : value] = 1;
            if (!x || !y || x + 1 == VIDEO_SCALE_W(bg.dims) || y + 1 == VIDEO_SCALE_H(bg.dims))
               CHECK(value == 0, "soft coverage has a clear border without clipped edges");
         }
      for (x = 1; x < 255; x++)
         distinct += seen[x];
      CHECK(distinct > 20 && maximum && jump < maximum / 4,
            "cached halo has smooth coverage rather than repeated hard glyph edges");
      at->dirty = false;
      bloom_driver->get_glyph(bloom->renderer_data, 'A');
      CHECK(!at->dirty, "pulsing a cached glyph needs no new rasterization or upload");
      font_driver_free(core); font_driver_free(bloom); font_driver_free(later);
   }
   read_should_fail = saved_read_failure;
}

int main(void)
{
   const font_renderer_driver_t *drv = NULL;
   void *handle = NULL;
   int ok;

   test_bloom();

#ifdef FONT_DRIVER_HAS_STROKES
   {
      unsigned face, c;
      unsigned ink[2] = {0, 0};
      int advances[95];
      const char *paths[3] = { NULL, FONT_DRIVER_BOLD, FONT_DRIVER_MONO };
      for (face = 0; face < 3; face++)
      {
         last_read_path = NULL;
         ok = font_renderer_create_default(&drv, &handle,
               paths[face], 32, FONT_ATLAS_FORMAT_A8);
         CHECK(ok && !last_read_path, "built-in text avoids file reads");
         if (!ok)
            return 1;
         for (c = 32; c <= 126; c++)
         {
            const struct font_glyph *g = drv->get_glyph(handle, c);
            if (!g)
               return 1;
            if (!face)
               advances[c - 32] = g->advance_x;
            else if (face == 1)
               CHECK(g->advance_x == advances[c - 32], "bold preserves layout");
            else
               CHECK(g->advance_x == 18, "statistics use equal ASCII columns");
            if (face < 2 && c == 'A')
            {
               const struct font_atlas *at = drv->get_atlas(handle);
               unsigned x, y;
               for (y = 0; y < VIDEO_SCALE_H(g->dims); y++)
                  for (x = 0; x < VIDEO_SCALE_W(g->dims); x++)
                     ink[face] += coverage(at, VIDEO_SCALE_W(g->atlas_pos) + x,
                           VIDEO_SCALE_H(g->atlas_pos) + y);
            }
         }
         drv->free(handle);
         handle = NULL;
      }
      CHECK(ink[1] > ink[0], "bold strokes add coverage");
   }
#endif

   /* 1. a path whose bytes are junk: stb must reject them, and
    *    create_default must free the buffer it read. */
   ok = font_renderer_create_default(&drv, &handle,
         "/tmp/san/garbage.ttf", 16, FONT_ATLAS_FORMAT_A8);
   printf("  junk font: create_default -> %d\n", ok);
   if (ok) { drv->free(handle); handle = NULL; }

   /* 2. No path and no readable font files. */
   last_read_path = NULL;
   read_should_fail = 1;
   ok = font_renderer_create_default(&drv, &handle,
         NULL, 16, FONT_ATLAS_FORMAT_A8);
#ifdef HAVE_LANGEXTRA
   CHECK(!last_read_path, "built-in default does not probe system fonts");
#endif
   printf("  no path:   create_default -> %d (%s)\n", ok,
          ok ? drv->ident : "none");
   CHECK(ok, "built-in fallback reached when nothing can be read");
   if (ok)
   {
      struct font_atlas *at = drv->get_atlas(handle);
      CHECK(at && at->buffer && at->dirty, "ASCII preloaded by default");
#ifdef HAVE_LANGEXTRA
      {
         static const unsigned codes[] = { 0x416, 0x5d0, 0xfe8d, 0xe01,
            0x30a2, 0x4e00, 0xac00, 0xd7a3, 0x1d60b,
            /* Screensaver snow, starfield and vortex particles */
            0x2744, 0x2745, 0x2746, 0x2605, 0x2726, 0x2734, 0x2736,
            0x2737, 0x2738, 0x2739, 0x25cf, 0x274b, 0x273d, 0x273b,
            0x25c9, 0x25c6 };
         unsigned i;
         for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++)
         {
            const struct font_glyph *g = drv->get_glyph(handle, codes[i]);
            CHECK(g && g->dims && g->advance_x > 0,
                  "file-free multilingual glyph");
         }
      }
#endif
      drv->free(handle);
   }

#ifdef HAVE_MENU
   last_read_path = NULL;
   ok = font_renderer_create_default(&drv, &handle,
         FONT_DRIVER_PARTICLES, 108, FONT_ATLAS_FORMAT_A8);
   CHECK(ok && !last_read_path, "screensaver avoids all font file reads");
   if (ok)
   {
      static const unsigned symbols[] = {
         0x2744, 0x2745, 0x2746, 0x2605, 0x2726, 0x2734, 0x2736,
         0x2737, 0x2738, 0x2739, 0x25cf, 0x274b, 0x273d, 0x273b,
         0x25c9, 0x25c6 };
      unsigned i;
      for (i = 0; i < sizeof(symbols) / sizeof(symbols[0]); i++)
      {
         const struct font_glyph *g = drv->get_glyph(handle, symbols[i]);
         CHECK(g && g->dims && g->advance_x == 108,
               "full-width screensaver particle");
      }
      drv->free(handle);
   }
#endif

   ok = font_renderer_create_with_preload(&drv, &handle,
         NULL, 16, FONT_ATLAS_FORMAT_A8, false);
   CHECK(ok, "on-demand font created");
   if (ok)
   {
      struct font_atlas *at = drv->get_atlas(handle);
      CHECK(at && at->buffer && !at->dirty, "empty atlas before layout");
      CHECK(drv->get_glyph(handle, 'A') && at && at->dirty,
            "first lookup populates atlas");
      if (at)
      {
         at->dirty = false;
         CHECK(drv->get_glyph(handle, 'A') && !at->dirty,
               "cached glyph requires no new upload");
      }
      drv->free(handle);
   }

   /* 3. an explicit path must be honoured, not replaced by whatever
    *    the renderer would have picked on its own. Asking the
    *    resolver unconditionally once swapped the menu font for the
    *    first system font on stb's candidate list. */
   {
      read_should_fail = 0;
      last_read_path   = NULL;
      ok = font_renderer_create_default(&drv, &handle,
            "/some/explicit/menu-font.ttf", 16, FONT_ATLAS_FORMAT_A8);
      CHECK(last_read_path
            && !strcmp(last_read_path, "/some/explicit/menu-font.ttf"),
            "explicit path is the one read, not a renderer default");
      if (ok)
         drv->free(handle);
   }

#ifdef HAVE_LANGEXTRA
   last_read_path = NULL;
   ok = font_renderer_create_default(&drv, &handle,
         "", 16, FONT_ATLAS_FORMAT_A16);
   CHECK(ok && !last_read_path, "empty path also uses built-in strokes");
   if (ok)
      drv->free(handle);

   last_read_path = NULL;
   test_font_reads = 0;
   read_should_fail = 1;
   ok = font_renderer_create_default(&drv, &handle,
         "/some/explicit/fallback-font.ttf", 16, FONT_ATLAS_FORMAT_A8);
   CHECK(ok && test_font_reads == 1 && last_read_path
         && !strcmp(last_read_path, "/some/explicit/fallback-font.ttf"),
         "missing language asset falls back without system substitution");
   if (ok)
      drv->free(handle);
#endif

   printf("%s (%d failures)\n", fails ? "FAILURES" : "all checks passed", fails);
   return fails ? 1 : 0;
}
