#ifndef RQR_INTERNAL_H
#define RQR_INTERNAL_H

#include <formats/rqr.h>

/* Internal sources supply a validated Model 2 side and row-major bits. */
struct rqr_source
{
   const void *ctx;
   int (*read)(const void *ctx, int pos);
};

bool rqr_decode_source(const struct rqr_source *source, int side,
      rqr_result_t *result);

#endif
