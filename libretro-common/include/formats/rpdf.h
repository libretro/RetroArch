#ifndef LIBRETRO_RPDF_H
#define LIBRETRO_RPDF_H
#include <stdint.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
typedef struct rpdf rpdf_t;
rpdf_t *rpdf_open(const char *path);
void rpdf_close(rpdf_t *pdf);
unsigned rpdf_pages(const rpdf_t *pdf);
unsigned rpdf_chapters(const rpdf_t *p);
unsigned rpdf_chapter_step(const rpdf_t *p, unsigned page, int next);
/* Caller owns the returned XRGB8888 bitmap. */
uint32_t *rpdf_render(const rpdf_t *pdf, unsigned page, int *width, int *height);
/* Each step magnifies the central viewport by another 50% of page-fit size. */
#define RPDF_MAX_ZOOM 4
uint32_t *rpdf_render_view(const rpdf_t *pdf, unsigned page, unsigned zoom,
      int *width, int *height);
RETRO_END_DECLS
#endif
