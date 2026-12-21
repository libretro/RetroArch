#ifndef LIBRETRO_RPDF_H
#define LIBRETRO_RPDF_H
#include <stdint.h>
#include <retro_common_api.h>
/* Unity builds and standalone consumers default to PDF support. */
#ifndef HAVE_RPDF
#define HAVE_RPDF 1
#endif

RETRO_BEGIN_DECLS
typedef struct rpdf rpdf_t;
#if HAVE_RPDF
rpdf_t *rpdf_open(const char *path);
void rpdf_close(rpdf_t *pdf);
uint64_t rpdf_file_size(const rpdf_t *pdf);
unsigned rpdf_pages(const rpdf_t *pdf);
unsigned rpdf_chapters(const rpdf_t *p);
unsigned rpdf_chapter_step(const rpdf_t *p, unsigned page, int next);
/* Caller owns the returned XRGB8888 bitmap. */
uint32_t *rpdf_render(const rpdf_t *pdf, unsigned page, int *width, int *height);
/* Each step magnifies the central viewport by another 50% of page-fit size. */
#define RPDF_MAX_ZOOM 4
uint32_t *rpdf_render_view(const rpdf_t *pdf, unsigned page, unsigned zoom,
      int *width, int *height);
#else
/* Shared image and spread controls can operate without a document. */
#define rpdf_open(path) ((rpdf_t*)0)
#define rpdf_close(pdf) ((void)0)
#define rpdf_file_size(pdf) 0u
#define rpdf_pages(pdf) 0u
#define rpdf_chapters(pdf) 0u
#define rpdf_chapter_step(pdf, page, next) (page)
#define rpdf_render(pdf, page, w, h) ((uint32_t*)0)
#define rpdf_render_view(pdf, page, zoom, w, h) ((uint32_t*)0)
#endif
RETRO_END_DECLS
#endif
