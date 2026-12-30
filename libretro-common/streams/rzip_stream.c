/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rzip_stream.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <retro_posix_source.h>
#include <retro_inline.h>

#include <string.h>
#ifdef _MSC_VER
#include <compat/msvc.h>
#endif
#include <file/file_path.h>

#include <streams/file_stream.h>
#include <streams/trans_stream.h>
#ifdef HAVE_RZSTD
#include <encodings/rzstd.h>
#endif

#include <streams/rzip_stream.h>

#ifdef HAVE_THREADS
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <features/features_cpu.h>
#endif

/* RZIP file format versions: 1 is chunks of deflate, 2 chunks of
 * Zstandard frames. The container is the same otherwise, and a reader
 * takes either where its codec is compiled in. */
#define RZIP_VERSION_DEFLATE 1
#define RZIP_VERSION_ZSTD    2
#define RZIP_VERSION RZIP_VERSION_DEFLATE
/* The Zstandard level. The built-in encoder runs at one speed
 * whatever the level today, about a fifth faster than deflate at
 * level 6 and a seventh larger; its decoder is seven times faster
 * than inflate, which is what a load pays. */
#define RZIP_ZSTD_LEVEL 3

/* Compression level
 * > zlib default of 6 provides the best
 *   balance between file size and
 *   compression speed */
#define RZIP_COMPRESSION_LEVEL 6

/* Upper bound on the per-chunk buffer size a crafted RZIP file is
 * allowed to request.  The default is 128 KiB; 64 MiB gives plenty
 * of headroom for legitimate archives while preventing a malformed
 * file from allocating gigabytes. */
#define RZIP_MAX_CHUNK_SIZE (64 * 1024 * 1024)

/* Header sizes (in bytes) */
#define RZIP_HEADER_SIZE 20
#define RZIP_CHUNK_HEADER_SIZE 4
/* Preserve codec output alignment while reserving space for the length. */
#define RZIP_OUTPUT_PREFIX 16

/* The codec every writer opened from here uses. Zstandard where the
 * codec is compiled in - several times deflate's speed at the same
 * size - and deflate otherwise; the frontend's setting changes it. A
 * reader takes either, from the file. */
static enum rzip_codec rzip_write_codec =
#ifdef HAVE_RZSTD
      RZIP_CODEC_ZSTD;
#else
      RZIP_CODEC_DEFLATE;
#endif

void rzipstream_set_write_codec(enum rzip_codec codec)
{
#ifndef HAVE_RZSTD
   codec = RZIP_CODEC_DEFLATE;
#endif
   rzip_write_codec = codec;
}

enum rzip_codec rzipstream_get_write_codec(void)
{
   return rzip_write_codec;
}

bool rzipstream_codec_available(enum rzip_codec codec)
{
   if (codec == RZIP_CODEC_DEFLATE)
      return true;
#ifdef HAVE_RZSTD
   if (codec == RZIP_CODEC_ZSTD)
      return true;
#endif
   return false;
}

/* Holds all metadata for an RZIP file stream */
#ifdef HAVE_THREADS
/* Maximum number of worker threads used for
 * parallel chunk compression */
#define RZIP_MAX_THREADS 8

enum rzip_slot_status
{
   RZIP_SLOT_EMPTY = 0,
   RZIP_SLOT_READY,
   RZIP_SLOT_DONE,
   RZIP_SLOT_ERROR
};

/* One in-flight compression job. Each slot is
 * statically owned by one worker thread, so it is
 * a two-party handshake: the writer publishes
 * in/in_size under a release store of READY, the
 * worker publishes out_size under a release store
 * of DONE or ERROR, and each side acquire-loads
 * status before touching the other's fields. No
 * lock is involved; 'wake' parks the worker */
typedef struct rzip_par_slot
{
   retro_eventcount_t wake;
   const uint8_t *in;
   uint8_t *out;
   uint32_t in_size;
   uint32_t out_size;
   retro_atomic_int_t status;
} rzip_par_slot_t;

struct rzip_par;

typedef struct rzip_par_worker
{
   sthread_t *thread;
   const struct trans_stream_backend *backend;
   void *stream;
   struct rzip_par *par;
   unsigned index;
} rzip_par_worker_t;

typedef struct rzip_par
{
   /* Parks the writer while the oldest slot is
    * still in flight; notified by every worker */
   retro_eventcount_t drain;
   rzip_par_slot_t slots[RZIP_MAX_THREADS];
   rzip_par_worker_t workers[RZIP_MAX_THREADS];
   uint32_t out_buf_size;
   unsigned num_threads;
   retro_atomic_int_t shutdown;
} rzip_par_t;
#endif

struct rzipstream;

#ifdef HAVE_THREADS
static void rzipstream_par_free(struct rzipstream *stream);
#endif

struct rzipstream
{
   uint64_t size;
   /* virtual_ptr: Used to track how much
    * uncompressed data has been read */
   uint64_t virtual_ptr;
   RFILE* file;
   const struct trans_stream_backend *deflate_backend;
   void *deflate_stream;
   const struct trans_stream_backend *inflate_backend;
   void *inflate_stream;
   uint8_t *in_buf;
   uint8_t *out_buf;
   uint32_t in_buf_size;
   uint32_t in_buf_ptr;
   uint32_t in_buf_len; /* read from the file, a reader's window only */
   uint32_t out_buf_size;
   uint32_t out_buf_ptr;
   uint32_t out_buf_occupancy;
   uint32_t chunk_size;
   /* RZIP_VERSION_DEFLATE or RZIP_VERSION_ZSTD: read from the header,
    * or chosen at open for a writer. */
   uint8_t  version;
#ifdef HAVE_THREADS
   rzip_par_t *par;
   unsigned par_cores;
   bool par_attempted;
#endif
   bool is_compressed;
   bool is_writing;
   bool in_window; /* in_buf holds file data from in_buf_ptr on */
   bool write_failed;
   bool read_failed;
};

/* Header Functions */

/* Fill a fixed-size field, preserving the short raw-file probe at EOF. */
static int64_t rzipstream_read_bytes(RFILE *file, uint8_t *dst, size_t len)
{
   size_t done = 0;
   while (done < len)
   {
      int64_t n = filestream_read(file, dst + done, len - done);
      if (n < 0 || (uint64_t)n > len - done)
         return -1;
      if (!n)
         break;
      done += (size_t)n;
   }
   return (int64_t)done;
}

/* Reads header information from RZIP file
 * > Detects whether file is compressed or
 *   uncompressed data
 * > If compressed, extracts uncompressed
 *   file/chunk sizes */
static bool rzipstream_read_file_header(rzipstream_t *stream)
{
   int64_t length;
   uint8_t header_bytes[RZIP_HEADER_SIZE];

   if (!stream)
      return false;

   /* Attempt to read header bytes */
   if ((length = rzipstream_read_bytes(stream->file,
        header_bytes, sizeof(header_bytes))) <= 0)
      return false;

   /* If file length is less than header size
    * then assume this is uncompressed data */

   /* Check 'magic numbers' - first 8 bytes
    * of header */
   if (
          (length       < RZIP_HEADER_SIZE)
       || (header_bytes[0] !=           35)  /* # */
       || (header_bytes[1] !=           82)  /* R */
       || (header_bytes[2] !=           90)  /* Z */
       || (header_bytes[3] !=           73)  /* I */
       || (header_bytes[4] !=           80)  /* P */
       || (header_bytes[5] !=          118)  /* v */
       || (   header_bytes[6] != RZIP_VERSION_DEFLATE
#ifdef HAVE_RZSTD
           && header_bytes[6] != RZIP_VERSION_ZSTD
#endif
          )                                  /* file format version number */
       || (header_bytes[7] !=           35)) /* # */
   {
      /* Reset file to start */
      if (filestream_seek(stream->file, 0, SEEK_SET) < 0)
         return false;
      /* Get 'raw' file size */
      stream->size          = filestream_get_size(stream->file);
      stream->is_compressed = false;
      return true;
   }

   stream->version = header_bytes[6];

   /* Get uncompressed chunk size - next 4 bytes */
   if ((stream->chunk_size = (
                            (uint32_t)header_bytes[11] << 24)
                         | ((uint32_t)header_bytes[10] << 16)
                         | ((uint32_t)header_bytes[9]  << 8)
                         |  (uint32_t)header_bytes[8]) == 0)
      return false;

   /* Bound decoded scratch and the compressed input limit derived
    * from the declared chunk size. */
   if (stream->chunk_size > RZIP_MAX_CHUNK_SIZE)
      return false;

   /* Get total uncompressed data size - next 8 bytes */
   stream->size = ((uint64_t)header_bytes[19] << 56)
                | ((uint64_t)header_bytes[18] << 48)
                | ((uint64_t)header_bytes[17] << 40)
                | ((uint64_t)header_bytes[16] << 32)
                | ((uint64_t)header_bytes[15] << 24)
                | ((uint64_t)header_bytes[14] << 16)
                | ((uint64_t)header_bytes[13] <<  8)
                |  (uint64_t)header_bytes[12];

   /* An empty file, as the writer leaves one, is the header alone */
   if (     !stream->size
         && filestream_get_size(stream->file) != RZIP_HEADER_SIZE)
      return false;

   /* Partial reads and views need at most one decoded chunk, or
    * the entire file if smaller. Whole chunks can still inflate
    * directly into the caller's destination without this scratch. */
   stream->out_buf_size = stream->size < stream->chunk_size
         ? (uint32_t)stream->size : stream->chunk_size;
   stream->is_compressed = true;
   return true;
}

static bool rzipstream_write_all(RFILE *file, const uint8_t *p, size_t len)
{
   for (;;)
   {
      int64_t n = filestream_write(file, p, len);
      if (n == (int64_t)len)
         return true;
      if (n <= 0 || (uint64_t)n > len)
         return false;
      p += n;
      len -= (size_t)n;
   }
}

/* Writes header information to RZIP file
 * > ID 'magic numbers' + uncompressed
 *   file/chunk sizes */
static bool rzipstream_write_file_header(rzipstream_t *stream)
{
   unsigned i;
   uint8_t header_bytes[RZIP_HEADER_SIZE];

   if (!stream)
      return false;

   /* Populate header array */
   for (i = 0; i < RZIP_HEADER_SIZE; i++)
      header_bytes[i] = 0;

   /* > 'Magic numbers' - first 8 bytes */
   header_bytes[0]    =        35;    /* # */
   header_bytes[1]    =        82;    /* R */
   header_bytes[2]    =        90;    /* Z */
   header_bytes[3]    =        73;    /* I */
   header_bytes[4]    =        80;    /* P */
   header_bytes[5]    =       118;    /* v */
   header_bytes[6]    = stream->version; /* file format version number */
   header_bytes[7]    =        35;    /* # */

   /* > Uncompressed chunk size - next 4 bytes */
   header_bytes[11]   = (stream->chunk_size >> 24) & 0xFF;
   header_bytes[10]   = (stream->chunk_size >> 16) & 0xFF;
   header_bytes[9]    = (stream->chunk_size >>  8) & 0xFF;
   header_bytes[8]    =  stream->chunk_size        & 0xFF;

   /* > Total uncompressed data size - next 8 bytes */
   header_bytes[19]   = (stream->size >> 56) & 0xFF;
   header_bytes[18]   = (stream->size >> 48) & 0xFF;
   header_bytes[17]   = (stream->size >> 40) & 0xFF;
   header_bytes[16]   = (stream->size >> 32) & 0xFF;
   header_bytes[15]   = (stream->size >> 24) & 0xFF;
   header_bytes[14]   = (stream->size >> 16) & 0xFF;
   header_bytes[13]   = (stream->size >>  8) & 0xFF;
   header_bytes[12]   =  stream->size        & 0xFF;

   /* Reset file to start */
   return filestream_seek(stream->file, 0, SEEK_SET) >= 0
         && rzipstream_write_all(stream->file, header_bytes, sizeof(header_bytes));
}

/* Stream Initialisation/De-initialisation */

/* Initialises all members of an rzipstream_t struct,
 * reading config from existing file header if available */
static bool rzipstream_init_stream(
      rzipstream_t *stream, const char *path, bool is_writing)
{
   unsigned file_mode;

   if (!stream)
      return false;

   /* Ensure stream has valid initial values */
   stream->size              = 0;
   stream->chunk_size        = RZIP_DEFAULT_CHUNK_SIZE;
   stream->file              = NULL;
   stream->deflate_backend   = NULL;
   stream->deflate_stream    = NULL;
   stream->inflate_backend   = NULL;
   stream->inflate_stream    = NULL;
   stream->in_buf            = NULL;
   stream->in_buf_size       = 0;
   stream->in_buf_ptr        = 0;
   stream->in_buf_len        = 0;
   stream->in_window         = false;
   stream->out_buf           = NULL;
   stream->out_buf_size      = 0;
   stream->out_buf_ptr       = 0;
   stream->out_buf_occupancy = 0;
#ifdef HAVE_THREADS
   stream->par               = NULL;
   stream->par_attempted     = false;
   stream->par_cores         = 0;
#endif

   /* Check whether this is a read or write stream */
   stream->is_writing = is_writing;
   stream->write_failed = false;
   stream->read_failed = false;
   if (stream->is_writing)
   {
      /* Written files are always compressed */
      stream->is_compressed = true;
      file_mode             = RETRO_VFS_FILE_ACCESS_WRITE;
   }
   /* For read files, must get compression status
    * from file itself... */
   else
      file_mode             = RETRO_VFS_FILE_ACCESS_READ;

   /* Open file. A writer hands over whole chunks, which gain nothing
    * from a buffer below. A reader may turn out to be of a plain file,
    * read in whatever pieces its caller likes. */
   if (!(stream->file = filestream_open(path, file_mode,
         stream->is_writing ? RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK
                            : RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;

   /* If file is open for writing, output header
    * (Size component cannot be written until
    * file is closed...) */
   if (stream->is_writing)
   {
      /* Note: could just write zeros here, but
       * still want to identify this as an RZIP
       * file if writing fails partway through */
      if (!rzipstream_write_file_header(stream))
         return false;
   }
   /* If file is open for reading, parse any existing
    * header */
   else if (!rzipstream_read_file_header(stream))
      return false;

   /* Initialise appropriate transform stream
    * and determine associated buffer sizes */
   if (stream->is_writing)
   {
      /* Compression: the backend the stream's version names */
#ifdef HAVE_RZSTD
      if (stream->version == RZIP_VERSION_ZSTD)
      {
         if (!(stream->deflate_backend = trans_stream_get_rzstd_encode_backend()))
            return false;
         if (!(stream->deflate_stream = stream->deflate_backend->stream_new()))
            return false;
         if (!stream->deflate_backend->define(
               stream->deflate_stream, "level", RZIP_ZSTD_LEVEL))
            return false;
      }
      else
#endif
      {
         if (!(stream->deflate_backend = trans_stream_get_zlib_deflate_backend()))
            return false;

         if (!(stream->deflate_stream = stream->deflate_backend->stream_new()))
            return false;

         /* Set compression level */
         if (!stream->deflate_backend->define(
               stream->deflate_stream, "level", RZIP_COMPRESSION_LEVEL))
            return false;
      }
   }
   /* When reading, don't need an inflate transform
    * stream (or buffers) if source file is uncompressed */
   else if (stream->is_compressed)
   {
      /* Decompression: the backend the file's version names */
#ifdef HAVE_RZSTD
      if (stream->version == RZIP_VERSION_ZSTD)
      {
         if (!(stream->inflate_backend = trans_stream_get_rzstd_decode_backend()))
            return false;
      }
      else
#endif
      if (!(stream->inflate_backend = trans_stream_get_zlib_inflate_backend()))
         return false;

      if (!(stream->inflate_stream = stream->inflate_backend->stream_new()))
         return false;
   }

   /* Writers allocate input scratch only for partial chunks, and
    * serial output scratch only when not using a worker slot. */
   return true;
}

/* free()'s all members of an rzipstream_t struct
 * > Also closes associated file, if currently open */
static int rzipstream_free_stream(rzipstream_t *stream)
{
   int ret = 0;

   if (!stream)
      return -1;

#ifdef HAVE_THREADS
   /* Stop and free parallel compression pool */
   rzipstream_par_free(stream);
#endif

   /* Free transform streams */
   if (stream->deflate_stream && stream->deflate_backend)
      stream->deflate_backend->stream_free(stream->deflate_stream);

   stream->deflate_stream  = NULL;
   stream->deflate_backend = NULL;

   if (stream->inflate_stream && stream->inflate_backend)
      stream->inflate_backend->stream_free(stream->inflate_stream);

   stream->inflate_stream  = NULL;
   stream->inflate_backend = NULL;

   /* Free buffers */
   if (stream->in_buf)
      free(stream->in_buf);
   stream->in_buf = NULL;

   if (stream->out_buf)
      free(stream->out_buf);
   stream->out_buf = NULL;

   /* Close file */
   if (stream->file)
      ret = filestream_close(stream->file);
   stream->file = NULL;

   free(stream);

   return ret;
}

/* File Open */

/* Opens a new or existing RZIP file
 * > Supported 'mode' values are:
 *   - RETRO_VFS_FILE_ACCESS_READ
 *   - RETRO_VFS_FILE_ACCESS_WRITE
 * > When reading, 'path' may reference compressed
 *   or uncompressed data
 * Returns NULL if arguments are invalid, file
 * is invalid or an IO error occurs */
rzipstream_t* rzipstream_open(const char *path, unsigned mode)
{
   rzipstream_t *stream = NULL;

   /* Sanity check
    * > Only RETRO_VFS_FILE_ACCESS_READ and
    *   RETRO_VFS_FILE_ACCESS_WRITE are supported */
   if (
          (   (mode != RETRO_VFS_FILE_ACCESS_READ)
           && (mode != RETRO_VFS_FILE_ACCESS_WRITE)))
      return NULL;

   /* If opening in read mode, ensure file exists */
   if (   (mode == RETRO_VFS_FILE_ACCESS_READ)
       && !path_is_valid(path))
      return NULL;

   /* Allocate stream object */
   if (!(stream = (rzipstream_t*)malloc(sizeof(*stream))))
      return NULL;

   stream->is_compressed   = false;
   stream->is_writing      = false;
   stream->size            = 0;
   stream->chunk_size      = 0;
   stream->virtual_ptr     = 0;
   stream->file            = NULL;
   stream->deflate_backend = NULL;
   stream->deflate_stream  = NULL;
   stream->inflate_backend = NULL;
   stream->inflate_stream  = NULL;
   stream->in_buf          = NULL;
   stream->in_buf_size     = 0;
   stream->in_buf_ptr      = 0;
   stream->out_buf         = NULL;
   stream->out_buf_size    = 0;
   stream->out_buf_ptr     = 0;
   stream->out_buf_occupancy = 0;
   /* A writer's version is the codec chosen for writing; a reader's
    * comes from the file's header. */
   stream->version         = RZIP_VERSION_DEFLATE;
#ifdef HAVE_RZSTD
   if (rzip_write_codec == RZIP_CODEC_ZSTD)
      stream->version      = RZIP_VERSION_ZSTD;
#endif

   /* Initialise stream */
   if (!rzipstream_init_stream(
         stream, path,
         (mode == RETRO_VFS_FILE_ACCESS_WRITE)))
   {
      rzipstream_free_stream(stream);
      return NULL;
   }

   return stream;
}

/* File Read */

/* How much of the file a reader takes at once. Small enough that a slow
 * card answers within a frame or two, as it has to for one large chunk. */
#define RZIP_READ_WINDOW 32768

/* Room for @len bytes in in_buf, keeping those not yet taken */
static bool rzipstream_window_reserve(rzipstream_t *stream, uint32_t len)
{
   uint8_t *buf;
   uint32_t left = stream->in_buf_len - stream->in_buf_ptr;
   /* A file of one chunk has nothing to read ahead for */
   uint32_t cap  = stream->size > stream->chunk_size ? RZIP_READ_WINDOW : 4096;
   if (len <= stream->in_buf_size)
   {
      if (stream->in_buf_ptr && left)
         memmove(stream->in_buf, stream->in_buf + stream->in_buf_ptr, left);
   }
   else
   {
      while (cap < len)
         cap <<= 1;
      if (!left)
      {
         /* Not both allocations at once */
         free(stream->in_buf);
         stream->in_buf      = NULL;
         stream->in_buf_size = 0;
      }
      if (!(buf = (uint8_t*)malloc(cap)))
         return false;
      if (left)
      {
         memcpy(buf, stream->in_buf + stream->in_buf_ptr, left);
         free(stream->in_buf);
      }
      stream->in_buf      = buf;
      stream->in_buf_size = cap;
   }
   stream->in_buf_ptr = 0;
   stream->in_buf_len = left;
   return true;
}

/* The file's next @len bytes, good until the next take. @ahead fills the
 * window behind them, so most chunks and their headers cost no read. */
static const uint8_t *rzipstream_window_take(rzipstream_t *stream,
      uint32_t len, bool ahead)
{
   const uint8_t *at;
   if (stream->in_buf_len - stream->in_buf_ptr < len)
   {
      uint32_t want;
      if (!rzipstream_window_reserve(stream, len))
         return NULL;
      want = ahead ? stream->in_buf_size : len;
      while (stream->in_buf_len < len)
      {
         uint32_t room = want - stream->in_buf_len;
         int64_t n;
         if (ahead)
         {
            /* End on a page of the file: stdio serves the rest of a page
             * with a read of its own */
            uint32_t over = (uint32_t)(filestream_tell(stream->file) + room) & 4095;
            if (room - over >= len - stream->in_buf_len)
               room -= over;
         }
         n = filestream_read(stream->file,
               stream->in_buf + stream->in_buf_len, room);
         if (n <= 0 || n > (int64_t)room)
            return NULL;
         stream->in_buf_len += (uint32_t)n;
      }
   }
   at                  = stream->in_buf + stream->in_buf_ptr;
   stream->in_buf_ptr += len;
   return at;
}

/* Reads and decompresses the next chunk of data
 * in the RZIP file */
/* Inflates the next chunk into @dst, at most @dst_size bytes of it,
 * and says how many in @written. */
static bool rzipstream_inflate_chunk(rzipstream_t *stream,
      uint8_t *dst, uint32_t dst_size, uint32_t *written)
{
   const uint8_t *src = NULL;
   uint8_t chunk_header_bytes[RZIP_CHUNK_HEADER_SIZE];
   uint32_t compressed_chunk_size;
   uint32_t inflate_read;
   uint32_t inflate_written;
   enum trans_stream_error inflate_err = TRANS_STREAM_ERROR_NONE;

   if (!stream || !stream->inflate_backend || !stream->inflate_stream)
      return false;

   if (stream->in_window)
   {
      if (!(src = rzipstream_window_take(stream, RZIP_CHUNK_HEADER_SIZE, true)))
         return false;
      memcpy(chunk_header_bytes, src, RZIP_CHUNK_HEADER_SIZE);
   }
   else if (rzipstream_read_bytes(stream->file, chunk_header_bytes,
            sizeof(chunk_header_bytes)) != RZIP_CHUNK_HEADER_SIZE)
      return false;

   /* Get size of next compressed chunk */
   compressed_chunk_size = ( (uint32_t)chunk_header_bytes[3]  << 24)
                           | ((uint32_t)chunk_header_bytes[2] << 16)
                           | ((uint32_t)chunk_header_bytes[1] <<  8)
                           | (uint32_t)chunk_header_bytes[0];
   if (compressed_chunk_size == 0)
      return false;

   /* A compressed chunk cannot legitimately exceed its uncompressed
    * counterpart by more than zlib's small worst-case overhead.  Cap
    * at twice the declared chunk_size (which is itself already
    * sanity-capped on header read) to reject malformed inputs that
    * would otherwise provoke multi-gigabyte allocations on each
    * chunk read. */
   if (compressed_chunk_size > stream->chunk_size * 2)
      return false;

   /* The decoder consumes the entire span synchronously, before
    * the next file operation can invalidate it. */
   if (!stream->in_window)
   {
      int64_t got = filestream_view(stream->file, compressed_chunk_size, &src);
      if (!got || got > compressed_chunk_size || (got > 0 && !src))
         return false;
      if (got != compressed_chunk_size)
      {
         /* The file does not lend whole chunks: read it in steps from here */
         size_t used = got > 0 ? (size_t)got : 0;
         if (!rzipstream_window_reserve(stream, compressed_chunk_size))
            return false;
         if (used)
            memcpy(stream->in_buf, src, used);
         stream->in_buf_ptr = 0;
         stream->in_buf_len = (uint32_t)used;
         stream->in_window  = true;
      }
   }
   /* Nothing follows the last chunk */
   if (stream->in_window
         && !(src = rzipstream_window_take(stream, compressed_chunk_size,
               stream->size - stream->virtual_ptr > stream->chunk_size)))
      return false;
   stream->inflate_backend->set_in(stream->inflate_stream,
         src, compressed_chunk_size);

   stream->inflate_backend->set_out(
         stream->inflate_stream, dst, dst_size);

   /* Note: We have to set 'flush == true' here, otherwise we
    * can't guarantee that the entire chunk will be written
    * to the output buffer - this is inefficient, but not
    * much we can do... */
   /* trans() returns true both for "stream finished" and for "ran out of
    * input with the codec still mid-stream" - the latter reported as
    * TRANS_STREAM_ERROR_AGAIN - so the return value alone does not say
    * the chunk decompressed.  Without the error code a truncated chunk
    * passes every check below (all input consumed, some output written)
    * and its partial contents are handed back as if complete.  Demand
    * TRANS_STREAM_ERROR_NONE, which both backends set only on a
    * finalized stream. */
   if (!stream->inflate_backend->trans(
         stream->inflate_stream, true,
         &inflate_read, &inflate_written, &inflate_err))
      return false;

   if (inflate_err != TRANS_STREAM_ERROR_NONE)
      return false;

   /* Error checking */
   if (inflate_read != compressed_chunk_size)
      return false;

   if (   (inflate_written == 0)
       || (inflate_written > dst_size))
      return false;

   *written = inflate_written;
   return true;
}

/* The next chunk into the output buffer, to be read out of it */
static bool rzipstream_read_chunk(rzipstream_t *stream)
{
   uint32_t written = 0;
   if (!stream->out_buf &&
         !(stream->out_buf = (uint8_t*)malloc(stream->out_buf_size)))
      return false;
   if (!rzipstream_inflate_chunk(stream,
            stream->out_buf, stream->out_buf_size, &written))
   {
      /* A failed refill may have overwritten the previous chunk and
       * consumed input. Only a successful rewind can restore it. */
      stream->read_failed = true;
      return false;
   }
   /* Record current output buffer occupancy
    * and reset pointer */
   stream->out_buf_occupancy = written;
   stream->out_buf_ptr       = 0;
   return true;
}

int64_t rzipstream_view(rzipstream_t *stream, uint64_t len, const uint8_t **ptr)
{
   uint64_t avail;
   if (!stream || !ptr || stream->is_writing || stream->read_failed)
      return -1;
   if (!len)
      return 0;
   if (!stream->is_compressed)
      return filestream_view(stream->file,
            len > INT64_MAX ? INT64_MAX : (int64_t)len, ptr);
   if (stream->virtual_ptr >= stream->size)
      return 0;
   if (stream->out_buf_ptr >= stream->out_buf_occupancy
         && !rzipstream_read_chunk(stream))
      return -1;

   avail = stream->out_buf_occupancy - stream->out_buf_ptr;
   if (avail > stream->size - stream->virtual_ptr)
   {
      stream->read_failed = true;
      return -1;
   }
   if (len > avail)
      len = avail;
   *ptr = stream->out_buf + stream->out_buf_ptr;
   stream->out_buf_ptr += (uint32_t)len;
   stream->virtual_ptr += len;
   return (int64_t)len;
}

/* Reads (a maximum of) 'len' bytes from an RZIP file.
 * Returns actual number of bytes read, or -1 in
 * the event of an error */
int64_t rzipstream_read(rzipstream_t *stream, void *data, int64_t len)
{
   int64_t left;
   uint64_t remaining;
   bool through_eof;
   uint8_t *data_ptr = (uint8_t *)data;

   if (!stream || stream->is_writing || stream->read_failed || !data)
      return -1;

   /* If we are reading uncompressed data, simply
    * 'pass on' the direct file access request */
   if (!stream->is_compressed)
      return filestream_read(stream->file, data, len);

   if (len <= 0 || stream->virtual_ptr >= stream->size)
      return 0;
   remaining = stream->size - stream->virtual_ptr;
   through_eof = (uint64_t)len >= remaining;
   if (through_eof)
      len = (int64_t)remaining;
   left = len;

   while (left > 0)
   {
      int64_t read_size;
      if (stream->out_buf_ptr >= stream->out_buf_occupancy)
      {
         /* A read through EOF has room for every remaining chunk,
          * including a short final one. */
         if (through_eof || left >= stream->chunk_size)
         {
            uint32_t written = 0;
            uint32_t want = left < stream->chunk_size
                  ? (uint32_t)left : stream->chunk_size;
            if (!rzipstream_inflate_chunk(stream, data_ptr, want, &written))
            {
               stream->read_failed = true;
               return -1;
            }
            data_ptr            += written;
            left                -= written;
            stream->virtual_ptr += written;
            continue;
         }
         if (!rzipstream_read_chunk(stream))
            return -1;
      }

      /* Get amount of data to 'read out' this loop
       * > i.e. minimum of remaining output buffer
       *   occupancy and remaining 'read data' size */
      if ((read_size = stream->out_buf_occupancy - stream->out_buf_ptr) >
            left)
         read_size = left;

      /* Copy as much cached data as possible into
       * the read buffer */
      memcpy(data_ptr, stream->out_buf + stream->out_buf_ptr, (size_t)read_size);

      /* Increment pointers and remaining length */
      stream->out_buf_ptr += read_size;
      data_ptr            += read_size;
      left                -= read_size;

      stream->virtual_ptr += read_size;
   }

   return len;
}

unsigned rzipstream_write_batch(void)
{
#ifdef HAVE_THREADS
   /* Two cores are left to whoever has a frame to finish meanwhile */
   unsigned cores = cpu_features_get_core_amount();
   if (cores > RZIP_MAX_THREADS + 2)
      return RZIP_MAX_THREADS;
   if (cores > 4)
      return cores - 2;
#endif
   return 2;
}

/* Reads next character from an RZIP file.
 * Returns character value, or EOF if no data
 * remains.
 * Note: Always returns EOF if file is open
 * for writing. */
int rzipstream_getc(rzipstream_t *stream)
{
   if (!stream || stream->is_writing || stream->read_failed)
      return EOF;
   if (!stream->is_compressed)
      return filestream_getc(stream->file);
   if (stream->virtual_ptr >= stream->size)
      return EOF;
   if (stream->out_buf_ptr >= stream->out_buf_occupancy
         && !rzipstream_read_chunk(stream))
      return EOF;
   stream->virtual_ptr++;
   return stream->out_buf[stream->out_buf_ptr++];
}

/* Reads one line from an RZIP file and stores it
 * in the character array pointed to by 's'.
 * It stops reading when either (len-1) characters
 * are read, the newline character is read, or the
 * end-of-file is reached, whichever comes first.
 * On success, returns 's'. In the event of an error,
 * or if end-of-file is reached and no characters
 * have been read, returns NULL. */
char* rzipstream_gets(rzipstream_t *stream, char *s, size_t len)
{
   size_t done = 0;
   if (!stream || stream->is_writing || stream->read_failed || !s || !len)
      return NULL;
   if (!stream->is_compressed)
      return filestream_gets(stream->file, s, len);

   /* Search the resident chunk before inflating another. Never
    * consume bytes beyond the line or the caller's capacity. */
   while (done < len - 1 && stream->virtual_ptr < stream->size)
   {
      const uint8_t *src, *nl;
      size_t take;
      if (stream->out_buf_ptr >= stream->out_buf_occupancy
            && !rzipstream_read_chunk(stream))
      {
         s[done] = '\0';
         return NULL;
      }

      src = stream->out_buf + stream->out_buf_ptr;
      take = stream->out_buf_occupancy - stream->out_buf_ptr;
      if (take > len - 1 - done)
         take = len - 1 - done;
      if (take > stream->size - stream->virtual_ptr)
         take = (size_t)(stream->size - stream->virtual_ptr);
      if (*src == '\n' || take == 1)
      {
         s[done] = (char)*src;
         nl = *src == '\n' ? src : NULL;
         take = 1;
      }
      else
      {
         nl = (const uint8_t*)memchr(src, '\n', take);
         if (nl)
            take = (size_t)(nl - src) + 1;
         memcpy(s + done, src, take);
      }
      stream->out_buf_ptr += (uint32_t)take;
      stream->virtual_ptr += take;
      done += take;
      if (nl)
         break;
   }
   s[done] = '\0';
   return done || len == 1 ? s : NULL;
}

/* Keep the stack window off the compressed and fully lent paths.
 * Once the raw file stops lending, finish with ordinary reads. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static bool rzipstream_compare_raw(RFILE *file, const uint8_t *mem, size_t len)
{
   uint8_t chunk[RZIPSTREAM_MATCHES_BUF_CHUNK];
   while (len)
   {
      size_t want = len < sizeof(chunk) ? len : sizeof(chunk);
      int64_t got = filestream_read(file, chunk, (int64_t)want);
      if (got <= 0 || (uint64_t)got > want || memcmp(chunk, mem, (size_t)got))
         return false;
      mem += (size_t)got;
      len -= (size_t)got;
   }
   return true;
}

/* Does the file at 'path' hold exactly 'len' bytes equal to 'data'?
 *
 * The rzip counterpart of filestream_matches_buf(), for the same
 * "has this changed since I last wrote it?" question, and answering
 * it the same way: the uncompressed size settles a mismatch before
 * anything is decompressed, and the comparison stops at the first
 * differing byte.
 *
 * False for a missing file, a size mismatch, a short or failed read,
 * or the first difference - all of which mean "write it". */
bool rzipstream_matches_buf(const char *path, const void *data, size_t len)
{
   const uint8_t *mem   = (const uint8_t*)data;
   bool           match = false;
   rzipstream_t  *stream;

   if (!path || !*path || (len && !data))
      return false;

   if (!(stream = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ)))
      return false;

   if (rzipstream_get_size(stream) != (int64_t)len)
      goto done;

   while (len)
   {
      const uint8_t *span = NULL;
      int64_t got = rzipstream_view(stream, len, &span);
      if (got < 0 && !stream->is_compressed)
      {
         match = rzipstream_compare_raw(stream->file, mem, len);
         goto done;
      }
      if (got <= 0 || (uint64_t)got > len || !span
            || memcmp(span, mem, (size_t)got))
         goto done;
      mem += (size_t)got;
      len -= (size_t)got;
   }
   match = true;

done:
   return rzipstream_close(stream) == 0 && match;
}

/* Reads all data from file specified by 'path' and
 * copies it to 'buf'.
 * - 'buf' will be allocated and must be free()'d manually.
 * - Allocated 'buf' size is equal to 'len'.
 * Returns false in the event of an error */
bool rzipstream_read_file(const char *path, void **s, int64_t *len)
{
   int64_t bytes_read       = 0;
   void *content_buf        = NULL;
   int64_t content_buf_size = 0;
   rzipstream_t *stream     = NULL;

   if (!s)
      return false;

   /* Attempt to open file */
   if (!(stream = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ)))
   {
      *s = NULL;
      return false;
   }

   /* Get file size */
   if ((content_buf_size = rzipstream_get_size(stream)) < 0)
      goto error;

   if ((uint64_t)content_buf_size >= SIZE_MAX)
      goto error;

   /* Allocate buffer */
   if (!(content_buf = malloc((size_t)content_buf_size + 1)))
      goto error;

   bytes_read = stream->is_compressed
      ? rzipstream_read(stream, content_buf, content_buf_size)
      : rzipstream_read_bytes(stream->file, (uint8_t*)content_buf,
            (size_t)content_buf_size);
   if (bytes_read != content_buf_size)
      goto error;

   if (rzipstream_close(stream) != 0)
   {
      stream = NULL;
      goto error;
   }

   /* Add NUL termination for easy/safe handling of strings.
    * Will only work with sane character formatting (Unix). */
   ((char*)content_buf)[bytes_read] = '\0';

   /* Assign buffer */
   *s = content_buf;

   /* Assign length value, if required */
   if (len)
      *len = bytes_read;

   return true;

error:
   if (stream)
      rzipstream_close(stream);
   stream = NULL;

   if (content_buf)
      free(content_buf);
   content_buf = NULL;

   if (len)
      *len = -1;

   *s = NULL;

   return false;
}

/* File Write */

/* Writers submit at most one default chunk per compression call. */
static uint32_t rzipstream_output_bound(const rzipstream_t *stream,
      uint32_t len)
{
#ifdef HAVE_RZSTD
   if (stream->version == RZIP_VERSION_ZSTD)
      return (uint32_t)rzstd_compress_bound(len);
#else
   (void)stream;
#endif
   /* Keep the twofold deflate allowance, with room for the zlib
    * wrapper and block overhead even on very short inputs. */
   return len < 32 ? 64 : len * 2;
}

static bool rzipstream_emit_chunk(RFILE *file, uint8_t *buf, uint32_t size)
{
   /* Compress directly after the little-endian length field. */
   buf += RZIP_OUTPUT_PREFIX - RZIP_CHUNK_HEADER_SIZE;
   buf[0] = (uint8_t)size;
   buf[1] = (uint8_t)(size >> 8);
   buf[2] = (uint8_t)(size >> 16);
   buf[3] = (uint8_t)(size >> 24);
   return rzipstream_write_all(file, buf, RZIP_CHUNK_HEADER_SIZE + size);
}

/* Each chunk must finish an independent stream. Consuming all input
 * alone does not guarantee that the codec wrote the final bytes. */
static uint32_t rzipstream_compress_chunk(
      const struct trans_stream_backend *backend, void *codec,
      const uint8_t *data, uint32_t len, uint8_t *out, uint32_t capacity)
{
   uint32_t consumed, written;
   enum trans_stream_error err = TRANS_STREAM_ERROR_NONE;
   backend->set_in(codec, data, len);
   backend->set_out(codec, out + RZIP_OUTPUT_PREFIX, capacity);
   if (!backend->trans(codec, true, &consumed, &written, &err)
         || err != TRANS_STREAM_ERROR_NONE || consumed != len
         || written > capacity)
      return 0;
   return written;
}

/* Compresses 'len' bytes of 'data' and writes the
 * result as the next RZIP file chunk */
static bool rzipstream_write_chunk_data(rzipstream_t *stream,
      const uint8_t *data, uint32_t len)
{
   uint32_t written;

   if (!stream || !stream->deflate_backend || !stream->deflate_stream)
      return false;

   /* Only the final chunk can be short. A previous full chunk
    * already reserved enough space for every subsequent write. */
   if (!stream->out_buf)
   {
      stream->out_buf_size = rzipstream_output_bound(stream, len);
      if (!(stream->out_buf = (uint8_t*)malloc(
                  RZIP_OUTPUT_PREFIX + stream->out_buf_size)))
         return false;
   }

   written = rzipstream_compress_chunk(stream->deflate_backend,
         stream->deflate_stream, data, len, stream->out_buf, stream->out_buf_size);
   return written && rzipstream_emit_chunk(stream->file, stream->out_buf, written);
}

#ifdef HAVE_THREADS
/* Worker thread: compresses chunks assigned to its
 * statically owned slot until shutdown is requested */
static void rzipstream_par_worker(void *data)
{
   rzip_par_worker_t *worker = (rzip_par_worker_t*)data;
   rzip_par_t *par           = worker->par;
   rzip_par_slot_t *slot     = &par->slots[worker->index];

   for (;;)
   {
      /* Park until the writer publishes READY or
       * shutdown. The re-check between prepare and
       * commit is what makes the sleep safe against
       * a notify racing the first check */
      for (;;)
      {
         int key;

         if (retro_atomic_load_acquire_int(&par->shutdown))
            return;
         if (retro_atomic_load_acquire_int(&slot->status) == RZIP_SLOT_READY)
            break;

         key = retro_eventcount_prepare_wait(&slot->wake);

         if (   retro_atomic_load_acquire_int(&par->shutdown)
             || (retro_atomic_load_acquire_int(&slot->status)
                   == RZIP_SLOT_READY))
         {
            retro_eventcount_cancel_wait(&slot->wake);
            continue;
         }
         retro_eventcount_commit_wait(&slot->wake, key);
      }

      slot->out_size = rzipstream_compress_chunk(worker->backend,
            worker->stream, slot->in, slot->in_size, slot->out, par->out_buf_size);
      retro_atomic_store_release_int(&slot->status,
            slot->out_size ? RZIP_SLOT_DONE : RZIP_SLOT_ERROR);
      retro_eventcount_notify(&par->drain);
   }
}

/* Tears down the parallel compression pool */
static void rzipstream_par_free(rzipstream_t *stream)
{
   unsigned i;
   rzip_par_t *par = stream->par;

   if (!par)
      return;

   retro_atomic_store_release_int(&par->shutdown, 1);
   for (i = 0; i < par->num_threads; i++)
      retro_eventcount_notify(&par->slots[i].wake);

   for (i = 0; i < RZIP_MAX_THREADS; i++)
   {
      if (par->workers[i].thread)
         sthread_join(par->workers[i].thread);
      par->workers[i].thread = NULL;

      if (par->workers[i].stream && par->workers[i].backend)
         par->workers[i].backend->stream_free(par->workers[i].stream);
      par->workers[i].stream = NULL;

      if (par->slots[i].out)
         free(par->slots[i].out);
      par->slots[i].out = NULL;

      retro_eventcount_free(&par->slots[i].wake);
   }

   retro_eventcount_free(&par->drain);

   free(par);
   stream->par = NULL;
}

/* Lazily creates the parallel compression pool, a worker for each of
 * @num_chunks as far as there are cores: a worker comes with a codec and
 * an output buffer, so none is started that a write has no chunk for.
 * Returns true if a usable pool exists on exit */
static bool rzipstream_par_init(rzipstream_t *stream, uint32_t num_chunks)
{
   unsigned i;
   unsigned num_threads;
   rzip_par_t *par = stream->par;

   if (par && par->num_threads >= num_chunks)
      return true;

   if (!par)
   {
      /* Only attempt pool creation once per stream */
      if (stream->par_attempted)
         return false;
      stream->par_attempted = true;
      stream->par_cores     = cpu_features_get_core_amount();
   }

   num_threads = stream->par_cores;
   if (num_threads < 2)
      return false;
   if (num_threads > RZIP_MAX_THREADS)
      num_threads = RZIP_MAX_THREADS;
   if (num_threads > num_chunks)
      num_threads = num_chunks;

   if (!par)
   {
      if (!(par = (rzip_par_t*)calloc(1, sizeof(*par))))
         return false;

      par->out_buf_size = rzipstream_output_bound(stream, stream->chunk_size);
      retro_atomic_int_init(&par->shutdown, 0);

      if (!retro_eventcount_init(&par->drain))
         goto error;
   }

   /* All slots are drained between writes, so the ring may grow here */
   for (i = par->num_threads; i < num_threads; i++)
   {
      rzip_par_worker_t *worker = &par->workers[i];

      worker->par     = par;
      worker->index   = i;

      worker->backend = stream->deflate_backend;
      if (!worker->backend)
         goto error;
      if (!(worker->stream = worker->backend->stream_new()))
         goto error;
      if (!worker->backend->define(
            worker->stream, "level",
#ifdef HAVE_RZSTD
            stream->version == RZIP_VERSION_ZSTD ? RZIP_ZSTD_LEVEL :
#endif
            RZIP_COMPRESSION_LEVEL))
         goto error;

      if (!(par->slots[i].out = (uint8_t*)malloc(
                  RZIP_OUTPUT_PREFIX + par->out_buf_size)))
         goto error;

      retro_atomic_int_init(&par->slots[i].status, RZIP_SLOT_EMPTY);
      if (!retro_eventcount_init(&par->slots[i].wake))
         goto error;

      if (!(worker->thread = sthread_create(
            rzipstream_par_worker, worker)))
         goto error;

      par->num_threads = i + 1;
   }

   stream->par = par;
   return true;

error:
   stream->par = par;
   rzipstream_par_free(stream);
   return false;
}

/* Compresses 'num_chunks' whole chunks from 'data'
 * across the worker pool and writes the results to
 * file in order. Returns false on any compression
 * or IO error (all in-flight jobs are still drained
 * before returning) */
static bool rzipstream_write_chunks_parallel(rzipstream_t *stream,
      const uint8_t *data, uint32_t num_chunks)
{
   rzip_par_t *par      = stream->par;
   uint32_t chunk_size  = stream->chunk_size;
   uint32_t num_slots   = par->num_threads;
   uint32_t dispatched  = 0;
   uint32_t drained     = 0;
   bool failed          = false;

   while (   (drained < dispatched)
          || (!failed && (dispatched < num_chunks)))
   {
      rzip_par_slot_t *slot = NULL;
      int st                = RZIP_SLOT_EMPTY;

      /* Dispatch until the slot window is full */
      if (   !failed
          && (dispatched < num_chunks)
          && ((dispatched - drained) < num_slots))
      {
         slot = &par->slots[dispatched % num_slots];

         slot->in       = data + (size_t)dispatched * chunk_size;
         slot->in_size  = chunk_size;
         slot->out_size = 0;
         retro_atomic_store_release_int(&slot->status, RZIP_SLOT_READY);
         retro_eventcount_notify(&slot->wake);

         dispatched++;
         continue;
      }

      /* Drain oldest in-flight chunk (in-order emission).
       * Park on the pool's drain eventcount; any worker
       * finishing notifies it, and the re-check between
       * prepare and commit closes the lost-wakeup window */
      slot = &par->slots[drained % num_slots];

      for (;;)
      {
         int key;

         st = retro_atomic_load_acquire_int(&slot->status);
         if ((st == RZIP_SLOT_DONE) || (st == RZIP_SLOT_ERROR))
            break;

         key = retro_eventcount_prepare_wait(&par->drain);
         st  = retro_atomic_load_acquire_int(&slot->status);
         if ((st == RZIP_SLOT_DONE) || (st == RZIP_SLOT_ERROR))
         {
            retro_eventcount_cancel_wait(&par->drain);
            break;
         }
         retro_eventcount_commit_wait(&par->drain, key);
      }

      if (st == RZIP_SLOT_ERROR)
         failed = true;
      if (!failed && !rzipstream_emit_chunk(stream->file, slot->out, slot->out_size))
         failed = true;
      retro_atomic_store_relaxed_int(&slot->status, RZIP_SLOT_EMPTY);
      drained++;
   }

   return !failed;
}
#endif

/* Compresses currently cached data and writes it
 * as the next RZIP file chunk */
static bool rzipstream_write_chunk(rzipstream_t *stream)
{
   if (!rzipstream_write_chunk_data(stream,
         stream->in_buf, stream->in_buf_ptr))
      return false;

   /* Reset input buffer pointer */
   stream->in_buf_ptr = 0;

   return true;
}

/* Small incremental writes can finish well below a full chunk.
 * Grow at most once and keep a spare byte for formatted output. */
static bool rzipstream_grow_input(rzipstream_t *stream, uint32_t need)
{
   uint8_t *buf;
   uint32_t cap = stream->chunk_size;
   if (need <= 8192 && cap > 8192)
      cap = 8192;
   buf = stream->in_buf
         ? (uint8_t*)realloc(stream->in_buf, (size_t)cap + 1)
         : (uint8_t*)malloc((size_t)cap + 1);
   if (!buf)
      return false;
   stream->in_buf = buf;
   stream->in_buf_size = cap;
   return true;
}

/* Keep chunk processing and worker setup off the cached write path. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int64_t rzipstream_write_slow(rzipstream_t *stream,
      const void *data, int64_t len)
{
   int64_t _len = len;
   const uint8_t *data_ptr = (const uint8_t *)data;

   /* Process input data */
   while (_len > 0)
   {
      int64_t cache_size = 0;

      /* If input buffer is full, compress and write to disk */
      if (stream->in_buf_ptr >= stream->chunk_size)
         if (!rzipstream_write_chunk(stream))
            goto error;

      /* Fast path: if no data is currently cached and
       * at least one whole chunk remains in the caller's
       * buffer, compress directly from the caller's buffer
       * (avoids a redundant memcpy through in_buf) */
      if (   (stream->in_buf_ptr == 0)
          && (_len >= (int64_t)stream->chunk_size))
      {
#ifdef HAVE_THREADS
         uint32_t num_chunks =
               (uint32_t)(_len / (int64_t)stream->chunk_size);

         /* Multiple whole chunks pending: compress them
          * concurrently across the worker pool. Chunks
          * are independent zlib streams, so output is
          * byte-identical to the serial path */
         if (   (num_chunks >= 2)
             && rzipstream_par_init(stream, num_chunks))
         {
            int64_t processed =
                  (int64_t)num_chunks * (int64_t)stream->chunk_size;

            if (!rzipstream_write_chunks_parallel(stream,
                  data_ptr, num_chunks))
               goto error;

            data_ptr            += processed;
            _len                -= processed;

            stream->size        += processed;
            stream->virtual_ptr += processed;
            continue;
         }
#endif
         if (!rzipstream_write_chunk_data(stream,
               data_ptr, stream->chunk_size))
            goto error;

         data_ptr            += stream->chunk_size;
         _len                -= stream->chunk_size;

         stream->size        += stream->chunk_size;
         stream->virtual_ptr += stream->chunk_size;
         continue;
      }

      /* Get amount of data to cache during this loop
       * > i.e. minimum of space remaining in input buffer
       *   and remaining 'write data' size */
      if ((cache_size = stream->chunk_size - stream->in_buf_ptr) > _len)
         cache_size = _len;

      /* Copy as much data as possible into
       * the input buffer */
      if (cache_size > stream->in_buf_size - stream->in_buf_ptr
            && !rzipstream_grow_input(stream,
               stream->in_buf_ptr + (uint32_t)cache_size))
         goto error;
      memcpy(stream->in_buf + stream->in_buf_ptr, data_ptr, (size_t)cache_size);

      /* Increment pointers and remaining length */
      stream->in_buf_ptr  += cache_size;
      data_ptr            += cache_size;
      _len                -= cache_size;

      stream->size        += cache_size;
      stream->virtual_ptr += cache_size;
   }

   /* We always write the specified number of bytes
    * (unless rzipstream_write_chunk() fails, in
    * which we register a complete failure...) */
   return len;

error:
   /* Never replay a partial chunk or finalize a failed save. */
   stream->write_failed = true;
   return -1;
}

static INLINE int64_t rzipstream_write_validated(rzipstream_t *stream,
      const void *data, int64_t len)
{
   if (!len)
      return 0;
   if (len <= stream->in_buf_size - stream->in_buf_ptr
         && len < stream->chunk_size)
   {
      memcpy(stream->in_buf + stream->in_buf_ptr, data, (size_t)len);
      stream->in_buf_ptr  += (uint32_t)len;
      stream->size        += len;
      stream->virtual_ptr += len;
      return len;
   }
   return rzipstream_write_slow(stream, data, len);
}

/* Writes 'len' bytes to an RZIP file.
 * Returns actual number of bytes written, or -1
 * in the event of an error */
int64_t rzipstream_write(rzipstream_t *stream, const void *data, int64_t len)
{
   if (!stream || !stream->is_writing || stream->write_failed
         || !data || len < 0 || (uint64_t)len > SIZE_MAX)
      return -1;

   return rzipstream_write_validated(stream, data, len);
}

/* Writes a single character to an RZIP file.
 * Returns character written, or EOF in the event
 * of an error */
int rzipstream_putc(rzipstream_t *stream, int c)
{
   char c_char = (char)c;
   if (stream && stream->is_writing && !stream->write_failed
         && rzipstream_write_validated(stream, &c_char, 1) == 1)
      return (int)(unsigned char)c;
   return EOF;
}

/* A line exceeding the available space needs a second pass. The first pass did
 * not advance the cursor, so the writer can reuse its space. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static bool rzipstream_printf_spill(rzipstream_t *stream, const char *format,
      va_list args, int len)
{
   size_t cap = (size_t)len + 1;
   char *line;
   bool ok;

   /* A small binary prefix may have reserved only part of a chunk.
    * Retry directly in the enlarged buffer if the line fits the chunk. */
   if ((uint32_t)len <= stream->chunk_size - stream->in_buf_ptr)
   {
      if (!rzipstream_grow_input(stream, stream->chunk_size)
            || vsnprintf((char*)stream->in_buf + stream->in_buf_ptr,
                  cap, format, args) != len)
         return false;
      stream->in_buf_ptr += len;
      stream->size += len;
      stream->virtual_ptr += len;
      return true;
   }

   line = (char*)malloc(cap);
   if (!line)
      return false;
   ok = vsnprintf(line, cap, format, args) == len
         && rzipstream_write(stream, line, len) == len;
   free(line);
   return ok;
}

/* A truncated vsnprintf still processes the entire line. Try
 * growing a nearly full small buffer before formatting. If growth
 * fails, the line may still fit in the remaining space. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static bool rzipstream_printf_prepare(rzipstream_t *stream)
{
   if (stream->in_buf_size < stream->chunk_size)
      return rzipstream_grow_input(stream, stream->chunk_size)
            || stream->in_buf_ptr < stream->in_buf_size;
   return stream->in_buf_ptr < stream->chunk_size
         || rzipstream_write_chunk(stream);
}

/* Format directly into uncommitted space in the current chunk. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int rzipstream_format_line(rzipstream_t *stream, const char* format, va_list args)
{
   va_list copy;
   size_t avail;
   int len;
   if (stream->in_buf_size - stream->in_buf_ptr < 64
         && !rzipstream_printf_prepare(stream))
      goto error;

   avail = stream->in_buf_size - stream->in_buf_ptr;
#ifdef __va_copy
   __va_copy(copy, args);
#else
   va_copy(copy, args);
#endif
   len = vsnprintf((char*)stream->in_buf + stream->in_buf_ptr,
         avail + 1, format, args);
   if (len > 0)
   {
      if ((size_t)len <= avail)
      {
         stream->in_buf_ptr += len;
         stream->size += len;
         stream->virtual_ptr += len;
      }
      else if (!rzipstream_printf_spill(stream, format, copy, len))
         len = -1;
   }
   va_end(copy);
   if (len >= 0)
      return len;

error:
   stream->write_failed = true;
   return -1;
}

int rzipstream_vprintf(rzipstream_t *stream, const char* format, va_list args)
{
   int c;
   if (!stream || !stream->is_writing || stream->write_failed || !format)
      return -1;

   /* Single bytes need neither formatting nor speculative growth.
    * Leave widths, modifiers and compound formats to vsnprintf. */
   if (!*format)
      return 0;
   if (*format == '%')
   {
      if ((format[1] != 'c' && format[1] != '%') || format[2])
         return rzipstream_format_line(stream, format, args);
      c = format[1] == 'c' ? va_arg(args, int) : '%';
   }
   else if (format[1])
      return rzipstream_format_line(stream, format, args);
   else
      c = *format;

   return rzipstream_putc(stream, c) == EOF ? -1 : 1;
}

/* Writes formatted output to an RZIP file.
 * Returns actual number of bytes written, or -1
 * in the event of an error */
int rzipstream_printf(rzipstream_t *stream, const char* format, ...)
{
   va_list vl;
   int ret = 0;

   /* Initialise variable argument list */
   va_start(vl, format);

   /* Write variable argument list to file */
   ret = rzipstream_vprintf(stream, format, vl);

   /* End using variable argument list */
   va_end(vl);

   return ret;
}

/* Writes contents of 'data' buffer to file
 * specified by 'path'.
 * Returns false in the event of an error */
bool rzipstream_write_file(const char *path, const void *data, int64_t len)
{
   int64_t done = 0;
   rzipstream_t *stream;

   if (!data || len < 0 || (uint64_t)len > SIZE_MAX)
      return false;
   if (!(stream = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_WRITE)))
      return false;

   /* Keep complete chunks on the normal parallel-capable path. Since
    * no more writes follow, compress the tail directly from the caller
    * instead of allocating and filling an input buffer just for close. */
   if (len >= RZIP_DEFAULT_CHUNK_SIZE)
      done = rzipstream_write(stream, data,
            len - len % RZIP_DEFAULT_CHUNK_SIZE);
   if (done < 0 || (done < len && !rzipstream_write_chunk_data(stream,
               (const uint8_t*)data + (size_t)done, (uint32_t)(len - done))))
      stream->write_failed = true;
   else
      stream->size = (uint64_t)len;

   return rzipstream_close(stream) == 0;
}

/* File Control */

/* Keep file I/O off the cached first-chunk path. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void rzipstream_reposition(rzipstream_t *stream)
{
   if (filestream_seek(stream->file, RZIP_HEADER_SIZE, SEEK_SET) < 0)
   {
      if (stream->is_writing)
         stream->write_failed = true;
      else
         stream->read_failed = true;
      return;
   }

   stream->virtual_ptr = 0;
   if (stream->is_writing)
   {
      stream->in_buf_ptr = 0;
      stream->size       = 0;
   }
   else
   {
      /* The next caller chooses a loan, buffered read or direct decode. */
      stream->read_failed       = false;
      stream->in_buf_ptr        = 0;
      stream->in_buf_len        = 0;
      stream->out_buf_ptr       = 0;
      stream->out_buf_occupancy = 0;
   }
}

/* Rewinding a writer does not truncate any previous trailing chunks. */
void rzipstream_rewind(rzipstream_t *stream)
{
   if (!stream)
      return;
   if (!stream->is_compressed)
      filestream_rewind(stream->file);
   else if (stream->is_writing)
   {
      if (stream->virtual_ptr)
         rzipstream_reposition(stream);
   }
   else if (!stream->read_failed && stream->virtual_ptr == stream->out_buf_ptr)
   {
      /* Equal logical and buffer offsets identify the first chunk,
       * even when its last byte has just been consumed. */
      stream->virtual_ptr = 0;
      stream->out_buf_ptr = 0;
   }
   else
      rzipstream_reposition(stream);
}

/* File Status */

/* Returns total size (in bytes) of the *uncompressed*
 * data in an RZIP file.
 * (If reading an uncompressed file, this corresponds
 * to the 'physical' file size in bytes)
 * Returns -1 in the event of a error. */
int64_t rzipstream_get_size(rzipstream_t *stream)
{
   if (!stream)
      return -1;

   if (stream->is_compressed)
      return stream->size;
   return filestream_get_size(stream->file);
}

/* Returns EOF when no further *uncompressed* data
 * can be read from an RZIP file. */
int rzipstream_eof(rzipstream_t *stream)
{
   if (!stream)
      return -1;

   if (stream->is_compressed)
      return (stream->virtual_ptr >= stream->size) ?
            EOF : 0;
   return filestream_eof(stream->file);
}

int rzipstream_error(rzipstream_t *stream)
{
   /* A compressed rewind recovers the decoder even if the underlying
    * file still carries a sticky error from the failed operation. */
   return stream && (stream->is_compressed ? stream->read_failed
                                           : filestream_error(stream->file));
}

/* Returns the offset of the current byte of *uncompressed*
 * data relative to the beginning of an RZIP file.
 * Returns -1 in the event of a error. */
int64_t rzipstream_tell(rzipstream_t *stream)
{
   if (!stream)
      return -1;

   if (stream->is_compressed)
      return (int64_t)stream->virtual_ptr;
   return filestream_tell(stream->file);
}

/* Returns true if specified RZIP file contains
 * compressed content */
bool rzipstream_is_compressed(rzipstream_t *stream)
{
   return stream && stream->is_compressed;
}

/* File Close */

/* Closes RZIP file. If file is open for writing,
 * flushes any remaining buffered data to disk.
 * Returns -1 in the event of a error. */
int rzipstream_close(rzipstream_t *stream)
{
   if (!stream)
      return -1;

   /* If we are writing, ensure that any
    * remaining uncompressed data is flushed to
    * disk and update file header */
   if (stream->is_writing)
   {
      if (    stream->write_failed
            || ((stream->in_buf_ptr > 0)
            && !rzipstream_write_chunk(stream))
            || !rzipstream_write_file_header(stream))
      {
         /* Stream must be free()'d regardless */
         rzipstream_free_stream(stream);
         return -1;
      }
   }

   /* Free stream
    * > This also closes the file */
   return rzipstream_free_stream(stream);
}
