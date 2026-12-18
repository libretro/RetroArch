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
   uint32_t audio_bps;
} ravi_movie;

enum ravi_packet_type { RAVI_END, RAVI_VIDEO, RAVI_AUDIO, RAVI_ERROR };

int ravi_open(ravi_movie *movie, const uint8_t *data, size_t size);
enum ravi_packet_type ravi_next(ravi_movie *movie, const uint8_t **data,
      size_t *size);
/* File-backed classic AVI. Offsets point past each chunk header. */
typedef struct
{
   uint32_t offset, size, audio_pos;
   int key;
} ravi_entry;

typedef struct
{
   ravi_movie movie;
   ravi_entry *video, *audio;
   unsigned videos, audios;
   uint32_t audio_bytes, largest_packet;
   size_t allocated;
} ravi_index;

typedef int64_t (*ravi_read_at)(void *, uint64_t, uint8_t *, size_t);
int ravi_index_open(ravi_index *idx, ravi_read_at read_at, void *user, uint64_t size);
void ravi_index_free(ravi_index *idx);


typedef struct ravi_file ravi_file;
struct data_transfer;
ravi_file *ravi_file_open(const char *path, const ravi_index **index);
void ravi_file_close(ravi_file *file);
enum ravi_packet_type ravi_file_video(ravi_file *file, unsigned number,
      const uint8_t **data, size_t *len);
struct data_transfer *ravi_audio_window(const ravi_index *index, const char *path);
void *ravi_video_open(const char *path, size_t *charge);
struct data_transfer *ravi_video_audio(void *stream, const char *path);
uint32_t ravi_video_audio_bytes_per_second(void *stream);
#endif
