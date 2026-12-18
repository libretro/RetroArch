/* Classic RIFF AVI. Packet views borrow the caller's file buffer. */
#ifndef LIBRETRO_RAVI_H
#define LIBRETRO_RAVI_H
#include <stddef.h>
#include <stdint.h>

typedef struct
{
   const uint8_t *pos, *end;
} ravi_span;

typedef struct
{
   ravi_span movie, record;
   unsigned video, audio, width, height, scale, rate;
} ravi_movie;

enum ravi_packet_type { RAVI_END, RAVI_VIDEO, RAVI_AUDIO, RAVI_ERROR };

int ravi_open(ravi_movie *movie, const uint8_t *data, size_t size);
enum ravi_packet_type ravi_next(ravi_movie *movie, const uint8_t **data,
      size_t *size);
#endif
