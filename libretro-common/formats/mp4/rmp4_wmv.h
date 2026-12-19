#ifndef RMP4_WMV_H
#define RMP4_WMV_H
#include <retro_common_api.h>
#include <formats/rmp4.h>
#include <stddef.h>
#include <stdint.h>
RETRO_BEGIN_DECLS
typedef struct rmp4_wmv rmp4_wmv;
rmp4_wmv *rmp4_wmv_open(unsigned w, unsigned h, const uint8_t *config, size_t len);
void rmp4_wmv_free(rmp4_wmv *v);
int rmp4_wmv_decode(rmp4_wmv *v, const rmp4_track *track,
      const uint8_t *data, size_t size, int key,
      const uint8_t **frame);
RETRO_END_DECLS
#endif
