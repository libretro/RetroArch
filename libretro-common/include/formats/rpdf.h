#ifndef LIBRETRO_RPDF_H
#define LIBRETRO_RPDF_H
#include <stdint.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
typedef struct rpdf rpdf_t;
rpdf_t *rpdf_open(const char *path);
void rpdf_close(rpdf_t *pdf);
unsigned rpdf_pages(const rpdf_t *pdf);
/* Caller owns the returned XRGB8888 bitmap. */
uint32_t *rpdf_render(const rpdf_t *pdf, unsigned page, int *width, int *height);
RETRO_END_DECLS
#endif
