/* File-backed AVI playback. Each reader owns its handle so the audio
 * feeder never races the video worker's file position. */
#include <stdlib.h>
#include <string.h>
#include <formats/ravi.h>
#include <streams/file_stream.h>
#include <formats/data_transfer.h>

struct ravi_file
{
   RFILE *file;
   ravi_index idx;
   uint8_t *packet;
   size_t capacity;
};

static int64_t read_bytes(void *user, uint64_t pos, uint8_t *dst, size_t n)
{
   RFILE *file = (RFILE*)user;
   int64_t got = filestream_read_at(file, dst, n, pos);
   if (got >= 0) return got;
   if (filestream_seek(file, pos, RETRO_VFS_SEEK_POSITION_START) < 0) return -1;
   return filestream_read(file, dst, n);
}

static void close_file(void *user)
{
   ravi_file *f = (ravi_file*)user;
   if (!f) return;
   if (f->file) filestream_close(f->file);
   ravi_index_free(&f->idx);
   free(f->packet);
   free(f);
}

void ravi_file_close(ravi_file *f)
{
   close_file(f);
}

ravi_file *ravi_file_open(const char *path, const ravi_index **index)
{
   int64_t size;
   ravi_file *f = (ravi_file*)calloc(1, sizeof(*f));
   if (!f) return NULL;
   f->file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!f->file || (size = filestream_get_size(f->file)) < 12 ||
       !ravi_index_open(&f->idx, read_bytes, f->file, size))
   {
      close_file(f);
      return NULL;
   }
   *index = &f->idx;
   return f;
}

enum ravi_packet_type ravi_file_video(ravi_file *f, unsigned number,
      const uint8_t **data, size_t *len)
{
   const ravi_entry *e;
   if (number >= f->idx.videos) return RAVI_END;
   e = &f->idx.video[number];
   if (e->size > f->capacity)
   {
      uint8_t *packet = (uint8_t*)realloc(f->packet, e->size);
      if (!packet) return RAVI_ERROR;
      f->packet = packet;
      f->capacity = e->size;
   }
   if (e->size && read_bytes(f->file, e->offset, f->packet, e->size) != e->size)
      return RAVI_ERROR;
   *data = f->packet;
   *len = e->size;
   return RAVI_VIDEO;
}

/* Present the interleaved wb chunks as one seekable MP3 byte stream. */
static int64_t read_audio(void *user, uint64_t pos, uint8_t *dst, size_t n)
{
   ravi_file *f = (ravi_file*)user;
   unsigned lo = 0, hi = f->idx.audios;
   size_t done = 0;
   while (lo < hi)
   {
      unsigned mid = lo + (hi - lo) / 2;
      const ravi_entry *e = &f->idx.audio[mid];
      if (e->audio_pos + e->size <= pos) lo = mid + 1;
      else hi = mid;
   }
   while (done < n && lo < f->idx.audios)
   {
      const ravi_entry *e = &f->idx.audio[lo++];
      size_t skip = (size_t)pos - e->audio_pos;
      size_t take = e->size - skip;
      if (take > n - done) take = n - done;
      if (read_bytes(f->file, (uint64_t)e->offset + skip, dst + done, take) != (int64_t)take)
         return -1;
      pos += take;
      done += take;
   }
   return (int64_t)done;
}

data_transfer_t *ravi_audio_window(const ravi_index *index, const char *path)
{
   ravi_file *f;
   data_transfer_t *dt;
   size_t bytes;
   if (!index || !index->audio_bytes) return NULL;
   if (!data_transfer_reserve_supported() && index->audio_bytes > 4194304)
      return NULL;
   f = (ravi_file*)calloc(1, sizeof(*f));
   if (!f) return NULL;
   f->file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   bytes = index->audios * sizeof(ravi_entry);
   f->idx.audio = (ravi_entry*)malloc(bytes);
   if (!f->file || !f->idx.audio)
   {
      close_file(f);
      return NULL;
   }
   f->idx.audios = index->audios;
   memcpy(f->idx.audio, index->audio, bytes);
   dt = data_transfer_open_window_reader(index->audio_bytes, 65536, read_audio, f);
   if (!dt) close_file(f);
   else data_transfer_set_release(dt, close_file);
   return dt;
}
