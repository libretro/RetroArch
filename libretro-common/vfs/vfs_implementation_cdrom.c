/* Copyright  (C) 2010-2020 The RetroArch team
*
* ---------------------------------------------------------------------------------------
* The following license statement only applies to this file (vfs_implementation_cdrom.c).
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

#include <stdlib.h>
#include <string.h>

#include <vfs/vfs_implementation.h>
#include <vfs/vfs_implementation_file.h>
#include <vfs/vfs_implementation_cdrom.h>
#include <file/file_path.h>
#include <compat/fopen_utf8.h>
#include <cdrom/cdrom.h>
#include <memalign.h>
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <vfs/vfs_prefetch.h>
#endif

#if defined(_WIN32) && !defined(_XBOX)
#include <windows.h>
/* IOCTL_DVD_END_SESSION, CTL_CODE(FILE_DEVICE_DVD, 0x0403, METHOD_BUFFERED,
 * FILE_READ_ACCESS). Not from ntddcdvd.h or another winioctl.h: in a unity
 * build that set INITGUID (griffin) each would define the storage GUIDs
 * again. */
#define VFS_CDROM_IOCTL_DVD_END_SESSION 0x0033500CUL
#endif

#if defined(__APPLE__)
/* Implemented in cdrom.c; intentionally not in the public cdrom.h. */
int cdrom_macos_open(int index, void **out_plugin, void **out_mmc, int *out_fd);
void cdrom_macos_close(void *plugin, void *mmc, int fd);
#endif

const cdrom_toc_t* retro_vfs_file_get_cdrom_toc(
      const libretro_vfs_implementation_file *stream)
{
   return stream && stream->cdrom ? stream->cdrom->toc : NULL;
}

/* ---- what has been read of a disc ----
 *
 * A drive takes a tenth of a second to go from one place to another, and as
 * long for 2 KiB there as for 64. So all that is asked for is read by blocks
 * of 64 KiB and kept, for as long as any file of the drive is open, by all of
 * them together: what opens a disc often has a handle for each file on it.
 *
 * Several threads read at once, and none waits for another here. A slot is
 * pinned by those that copy out of it, by more than one at a time, and by the
 * one that fills it alone; who finds none free reads as if there was no cache.
 *
 * What is as large as a block goes straight to where it is wanted, and is not
 * kept: that is no search in small steps, and is as quick the next time. */
#define CDROM_CACHE_SLOT  65536
#define CDROM_CACHE_WAYS  8
#define CDROM_CACHE_SETS  64          /* 32 MiB in all, taken as it is filled */
#define CDROM_CACHE_FULL  (CDROM_CACHE_SLOT / 2048)
#define CDROM_CACHE_TOC   2352

struct cdrom_slot
{
   retro_atomic_int_t slot_pin;      /* > 0: readers, -1: being filled */
   retro_atomic_int_t slot_tag;      /* the block it has, 0: none */
   retro_atomic_int_t slot_used;     /* when it was last */
   unsigned slot_len;
};

struct cdrom_cache
{
   struct cdrom_slot slot[CDROM_CACHE_SETS * CDROM_CACHE_WAYS];
   uint8_t *cache_mem;
   retro_atomic_int_t cache_clock;
   retro_atomic_int_t cache_dead;     /* the disc it is of has been changed */
   /* 0: not known, 1: being put here, 2: what follows is of this disc */
   retro_atomic_int_t cache_known;
   uint64_t disc_bytes;         /* of a cooked image, or */
   cdrom_toc_t toc;             /* what there is of a CD's, */
   char *cue_buf;
   size_t cue_len;
   uint8_t raw_toc[CDROM_CACHE_TOC];  /* and what the drive says of it */
};

/* 0: there is none, -1: being made or let go, else its handles */
static struct
{
   retro_atomic_int_t users;
   struct cdrom_cache *cache;
} cdrom_drives[36];

static int cdrom_drive_index(char drive)
{
   if (drive >= '0' && drive <= '9')
      return drive - '0';
   if (drive >= 'A' && drive <= 'Z')
      return drive - 'A' + 10;
   if (drive >= 'a' && drive <= 'z')
      return drive - 'a' + 10;
   return -1;
}

static void cdrom_cache_free(struct cdrom_cache *c)
{
   if (!c)
      return;
   if (c->cache_mem)
      memalign_free(c->cache_mem);
   free(c->cue_buf);
   free(c);
}

/* The drive's, or NULL: it can be done without */
static struct cdrom_cache *cdrom_cache_get(char drive)
{
   const int i = cdrom_drive_index(drive);
   if (i < 0)
      return NULL;
   for (;;)
   {
      int n = retro_atomic_load_acquire_int(&cdrom_drives[i].users);
      if (n < 0)
         return NULL;
      if (n > 0)
      {
         if (retro_atomic_cas_int(&cdrom_drives[i].users, n, n + 1))
            return cdrom_drives[i].cache;
         continue;
      }
      if (!retro_atomic_cas_int(&cdrom_drives[i].users, 0, -1))
         continue;
      {
         struct cdrom_cache *c = (struct cdrom_cache*)calloc(1, sizeof(*c));
         if (c && !(c->cache_mem = (uint8_t*)memalign_alloc(4096,
                     (size_t)CDROM_CACHE_SLOT * CDROM_CACHE_SETS * CDROM_CACHE_WAYS)))
         {
            cdrom_cache_free(c);
            c = NULL;
         }
         cdrom_drives[i].cache = c;
         retro_atomic_store_release_int(&cdrom_drives[i].users, c ? 1 : 0);
         return c;
      }
   }
}

static void cdrom_cache_put(char drive)
{
   const int i = cdrom_drive_index(drive);
   for (;;)
   {
      int n = retro_atomic_load_acquire_int(&cdrom_drives[i].users);
      if (n > 1)
      {
         if (retro_atomic_cas_int(&cdrom_drives[i].users, n, n - 1))
            return;
      }
      else if (retro_atomic_cas_int(&cdrom_drives[i].users, 1, -1))
      {
         cdrom_cache_free(cdrom_drives[i].cache);
         cdrom_drives[i].cache = NULL;
         retro_atomic_store_release_int(&cdrom_drives[i].users, 0);
         return;
      }
   }
}

void retro_vfs_cdrom_disc_changed(char drive)
{
   const int i = cdrom_drive_index(drive);
   struct cdrom_cache *c;
   if (i < 0 || retro_atomic_load_acquire_int(&cdrom_drives[i].users) < 1
         || !(c = cdrom_cache_get(drive)))
      return;
   retro_atomic_store_release_int(&c->cache_dead, 1);
   cdrom_cache_put(drive);
}

/* Whether the cache is of the disc that is in the drive now, by what the drive
 * says of it: size bytes of a cooked image, or a CD's table of contents. If
 * nothing is known of it yet, it is of this one from now on. */
static bool cdrom_cache_same(struct cdrom_cache *c, uint64_t disc_bytes,
      const uint8_t *raw_toc, const cdrom_toc_t *toc, const char *cue_buf,
      size_t cue_len)
{
   if (retro_atomic_load_acquire_int(&c->cache_dead))
      return false;
   if (retro_atomic_cas_int(&c->cache_known, 0, 1))
   {
      if (raw_toc)
      {
         if (!(c->cue_buf = (char*)malloc(cue_len ? cue_len : 1)))
         {
            retro_atomic_store_release_int(&c->cache_known, 0);
            return false;
         }
         memcpy(c->cue_buf, cue_buf, cue_len);
         c->cue_len = cue_len;
         memcpy(&c->toc, toc, sizeof(c->toc));
         memcpy(c->raw_toc, raw_toc, sizeof(c->raw_toc));
      }
      c->disc_bytes = disc_bytes;
      retro_atomic_store_release_int(&c->cache_known, 2);
      return true;
   }
   if (retro_atomic_load_acquire_int(&c->cache_known) != 2)
      return false;
   if (c->disc_bytes == disc_bytes && (raw_toc != NULL) == (c->cue_buf != NULL)
         && (!raw_toc || !memcmp(c->raw_toc, raw_toc, sizeof(c->raw_toc))))
      return true;
   return false;
}

static void cdrom_cache_drop(libretro_vfs_implementation_file *stream)
{
   if (stream->cdrom->cache)
      cdrom_cache_put(stream->cdrom->drive);
   stream->cdrom->cache = NULL;
}

/* Copies up to len bytes from skip on out of a block, which is count sectors
 * from lba on, and is read if it is not there. 0: it is to be read otherwise. */
static size_t cdrom_cache_read(libretro_vfs_implementation_file *stream,
      unsigned block, unsigned lba, unsigned count, size_t skip,
      uint8_t *s, size_t len)
{
   struct cdrom_cache *c = stream->cdrom->cache;
   struct cdrom_slot *set, *slot = NULL;
   /* (the same block of another track is another) */
   const int tag = (int)(((unsigned)stream->cdrom->cur_track << 23 | block) + 1);
   const bool raw = !stream->cdrom->logical_blocks;
   uint8_t *mem;
   unsigned i, oldest = 0;

   if (stream->cdrom->media_changed || block >= 1U << 23)
      return 0;
   if (retro_atomic_load_acquire_int(&c->cache_dead))
      return 0;
   set = &c->slot[(block % CDROM_CACHE_SETS) * CDROM_CACHE_WAYS];
   for (i = 0; i < CDROM_CACHE_WAYS && !slot; i++)
      while (retro_atomic_load_acquire_int(&set[i].slot_tag) == tag)
      {
         const int n = retro_atomic_load_acquire_int(&set[i].slot_pin);
         if (n < 0)
            break;
         if (!retro_atomic_cas_int(&set[i].slot_pin, n, n + 1))
            continue;
         if (retro_atomic_load_acquire_int(&set[i].slot_tag) == tag)
            slot = &set[i];
         else
            retro_atomic_fetch_sub_int(&set[i].slot_pin, 1);
         break;
      }
   if (!slot)
   {
      const unsigned now = (unsigned)retro_atomic_load_acquire_int(&c->cache_clock);
      bool ok;
      for (i = 0; i < CDROM_CACHE_WAYS; i++)
      {
         const unsigned age = retro_atomic_load_acquire_int(&set[i].slot_tag)
            ? now - (unsigned)retro_atomic_load_acquire_int(&set[i].slot_used) + 1
            : ~0U;
         if (age > oldest && !retro_atomic_load_acquire_int(&set[i].slot_pin))
         {
            oldest = age;
            slot = &set[i];
         }
      }
      if (!slot || !retro_atomic_cas_int(&slot->slot_pin, 0, -1))
         return 0;
      retro_atomic_store_release_int(&slot->slot_tag, 0);
      mem = c->cache_mem + (size_t)(slot - c->slot) * CDROM_CACHE_SLOT;
      ok = !(raw ? cdrom_read_frames(stream, lba, count, mem)
                 : cdrom_read_blocks(stream, lba, count, mem));
      if (!ok)
      {
         retro_atomic_store_release_int(&slot->slot_pin, 0);
         return 0;
      }
      slot->slot_len = count * (raw ? 2352 : 2048);
      retro_atomic_store_release_int(&slot->slot_tag, tag);
      retro_atomic_store_release_int(&slot->slot_pin, 1);
   }
   mem = c->cache_mem + (size_t)(slot - c->slot) * CDROM_CACHE_SLOT;
   if (skip >= slot->slot_len)
      len = 0;
   else if (len > slot->slot_len - skip)
      len = slot->slot_len - skip;
   memcpy(s, mem + skip, len);
   retro_atomic_store_release_int(&slot->slot_used,
         retro_atomic_fetch_add_int(&c->cache_clock, 1));
   retro_atomic_fetch_sub_int(&slot->slot_pin, 1);
   return len;
}

/* A part of a track's raw sectors, the end of a block at most. 0: this is to
 * be read as it always was, by itself and more than once if need be. */
static size_t cdrom_cache_read_track(libretro_vfs_implementation_file *stream,
      const cdrom_track_t *track, int64_t pos, uint8_t *s, size_t len)
{
   const unsigned origin  = track->audio ? track->lba_start : track->lba;
   const unsigned sectors = track->track_bytes / 2352;
   const unsigned block   = (unsigned)(pos / 2352) / CDROM_FRAMES_MAX;
   const unsigned first   = block * CDROM_FRAMES_MAX;
   const unsigned count   = sectors - first < CDROM_FRAMES_MAX
      ? sectors - first : CDROM_FRAMES_MAX;
   const size_t skip      = (size_t)(pos - (int64_t)first * 2352);

   if (len > CDROM_FRAMES_MAX * 2352 - skip)
      len = CDROM_FRAMES_MAX * 2352 - skip;
   if (len == CDROM_FRAMES_MAX * 2352 && !((uintptr_t)s & 4095))
      return cdrom_read_frames(stream, origin + first, count, s) ? 0 : len;
   return stream->cdrom->cache ? cdrom_cache_read(stream, block,
         origin + first, count, skip, s, len) : 0;
}

/* ---- an audio track, before it is played ---- */

#ifdef HAVE_THREADS
#define CDROM_AHEAD_WINDOW (CDROM_FRAMES_MAX * 2352)   /* a third of a second */
#define CDROM_AHEAD_SLOTS  4

struct cdrom_ahead
{
   struct vfs_prefetch *p;
   /* the thread's own of what a command changes; it has the same device */
   libretro_vfs_implementation_file file;
   vfs_cdrom_t cdrom;
   cdrom_track_t track;
   uint8_t *room;
};

static int64_t cdrom_ahead_fetch(void *user, uint64_t off, uint8_t *s,
      size_t len)
{
   struct cdrom_ahead *a = (struct cdrom_ahead*)user;
   const unsigned first  = (unsigned)(off / 2352);
   unsigned count;

   if (off >= a->track.track_bytes)
      return 0;
   if (len > a->track.track_bytes - off)
      len = (size_t)(a->track.track_bytes - off);
   count = (unsigned)(len / 2352);
   if (cdrom_read_frames(&a->file, a->track.lba_start + first, count, a->room))
      return -1;
   memcpy(s, a->room, (size_t)count * 2352);
   return (int64_t)count * 2352;
}

static void cdrom_ahead_free(struct cdrom_ahead *a)
{
   if (!a)
      return;
   vfs_prefetch_free(a->p);
   if (a->room)
      memalign_free(a->room);
   free(a);
}

static struct cdrom_ahead *cdrom_ahead_new(
      const libretro_vfs_implementation_file *stream,
      const cdrom_track_t *track, int64_t pos)
{
   struct cdrom_ahead *a = (struct cdrom_ahead*)calloc(1, sizeof(*a));
   if (!a)
      return NULL;
   a->file        = *stream;
   a->cdrom.drive = stream->cdrom->drive;
   a->cdrom.toc   = stream->cdrom->toc;
   a->file.cdrom  = &a->cdrom;
   a->track       = *track;
   if (     (a->room = (uint8_t*)memalign_alloc(4096, CDROM_AHEAD_WINDOW))
         && (a->p = vfs_prefetch_new(cdrom_ahead_fetch, a, CDROM_AHEAD_WINDOW,
               CDROM_AHEAD_SLOTS, (uint64_t)pos)))
      return a;
   cdrom_ahead_free(a);
   return NULL;
}
#endif

int64_t retro_vfs_file_seek_cdrom(
      libretro_vfs_implementation_file *stream,
      int64_t offset, int whence)
{
   const char *ext = path_get_extension(stream->orig_path);
   const cdrom_toc_t *toc = retro_vfs_file_get_cdrom_toc(stream);
   if (stream->cdrom->device_only)
      return offset == 0 && (whence == SEEK_SET || whence == SEEK_CUR
            || whence == SEEK_END) ? 0 : -1;
   if (stream->cdrom->logical_blocks)
   {
      int64_t base;
      switch (whence)
      {
         case SEEK_SET:
            base = 0;
            break;
         case SEEK_CUR:
            base = stream->cdrom->byte_pos;
            break;
         case SEEK_END:
            base = (int64_t)stream->cdrom->disc_bytes;
            break;
         default:
            return -1;
      }
      if (offset < -base || offset > INT64_MAX - base)
         return -1;
      stream->cdrom->byte_pos = base + offset;
      return 0;
   }

   if (     (ext[0] == 'c' || ext[0] == 'C')
         && (ext[1] == 'u' || ext[1] == 'U')
         && (ext[2] == 'e' || ext[2] == 'E')
         &&  ext[3] == '\0')
   {
      int64_t base;
      switch (whence)
      {
         case SEEK_SET:
            base = 0;
            break;
         case SEEK_CUR:
            base = stream->cdrom->byte_pos;
            break;
         case SEEK_END:
            /* cue_len counts the buffer's terminating NUL. */
            base = stream->cdrom->cue_len
               ? (int64_t)stream->cdrom->cue_len - 1 : 0;
            break;
         default:
            return -1;
      }
      if (offset < -base || offset > INT64_MAX - base)
         return -1;
      stream->cdrom->byte_pos = base + offset;
#ifdef CDROM_DEBUG
      printf("[CDROM] Seek: Path %s Offset %" PRIu64 " is now at %" PRIu64 "\n",
            stream->orig_path,
            offset,
            stream->cdrom->byte_pos);
      fflush(stdout);
#endif
   }
   else if ( (ext[0] == 'b' || ext[0] == 'B')
         &&  (ext[1] == 'i' || ext[1] == 'I')
         &&  (ext[2] == 'n' || ext[2] == 'N')
         &&   ext[3] == '\0')
   {
      int64_t base, pos;
      unsigned origin;
      const cdrom_track_t *track;
      if (!toc || !stream->cdrom->cur_track
            || stream->cdrom->cur_track > toc->num_tracks)
         return -1;
      track = &toc->track[stream->cdrom->cur_track - 1];
      switch (whence)
      {
         case SEEK_SET:
            base = 0;
            break;
         case SEEK_CUR:
            base = stream->cdrom->byte_pos;
            break;
         case SEEK_END:
            base = track->track_bytes;
            break;
         default:
            return -1;
      }
      if (offset < -base || offset > INT64_MAX - base)
         return -1;
      pos = base + offset;
      origin = track->audio ? track->lba_start : track->lba;
      if ((uint64_t)(pos / 2352) > UINT32_MAX - origin)
         return -1;
      stream->cdrom->byte_pos = pos;
      stream->cdrom->cur_lba = origin + (unsigned)(pos / 2352);
      cdrom_lba_to_msf(stream->cdrom->cur_lba, &stream->cdrom->cur_min,
            &stream->cdrom->cur_sec, &stream->cdrom->cur_frame);
   }
   else
      return -1;

   return 0;
}

static bool retro_vfs_cdrom_parse_path(const char *path, vfs_cdrom_t *cdrom)
{
   const char *tail;
#if defined(_WIN32) && !defined(_XBOX)
   if (!path || strlen(path) < 8 || memcmp(path + 1, ":/drive", 7)
         || !((path[0] >= 'A' && path[0] <= 'Z')
            || (path[0] >= 'a' && path[0] <= 'z')))
      return false;
   cdrom->drive = path[0];
   tail = path + 8;
#elif (defined(__linux__) && !defined(ANDROID)) || defined(__APPLE__)
   if (!path || strlen(path) < 6 || memcmp(path, "drive", 5)
         || path[5] < '0' || path[5] > '9')
      return false;
   cdrom->drive = path[5];
   tail = path + 6;
#else
   (void)path;
   (void)cdrom;
   return false;
#endif
   cdrom->cur_track = 1;
   cdrom->device_only = strcmp(tail, ".device") == 0;
   if (cdrom->device_only || strcmp(tail, ".cue") == 0)
      return true;
#if !defined(__APPLE__)
   if (strcmp(tail, ".iso") == 0)
      return true;
#endif
   if (strlen(tail) != 12 || memcmp(tail, "-track", 6)
         || tail[6] < '0' || tail[6] > '9'
         || tail[7] < '0' || tail[7] > '9' || strcmp(tail + 8, ".bin"))
      return false;
   cdrom->cur_track = (unsigned char)((tail[6] - '0') * 10 + tail[7] - '0');
   return cdrom->cur_track != 0;
}

/* Takes what an open file of the drive has asked of it, if the disc still is
 * the one it was: one command, and not two for each track. */
static bool retro_vfs_cdrom_known(libretro_vfs_implementation_file *stream)
{
   vfs_cdrom_t *cdrom = stream->cdrom;
   struct cdrom_cache *c;
   uint8_t *raw_toc;
   const int i = cdrom_drive_index(cdrom->drive);
   bool ok = false;

   if (i < 0 || retro_atomic_load_acquire_int(&cdrom_drives[i].users) < 1
         || !(c = cdrom_cache_get(cdrom->drive)))
      return false;
   cdrom->cache = c;
   raw_toc = (uint8_t*)calloc(1, CDROM_CACHE_TOC);
   if (raw_toc && retro_atomic_load_acquire_int(&c->cache_known) == 2 && c->cue_buf
         && !cdrom_read_subq(stream, raw_toc, CDROM_CACHE_TOC)
         && cdrom_cache_same(c, 0, raw_toc, NULL, NULL, 0)
         && (cdrom->cue_buf = (char*)malloc(c->cue_len)))
   {
      memcpy(cdrom->cue_buf, c->cue_buf, c->cue_len);
      cdrom->cue_len = c->cue_len;
      memcpy(cdrom->toc, &c->toc, sizeof(*cdrom->toc));
      ok = true;
   }
   free(raw_toc);
   if (!ok)
      cdrom_cache_drop(stream);
   return ok;
}

void retro_vfs_file_open_cdrom(libretro_vfs_implementation_file *stream,
      const char *path, unsigned mode, unsigned hints)
{
   unsigned origin;
   const cdrom_track_t *track;
   const char *ext;
   (void)hints;
   if (!stream || !stream->cdrom || mode != RETRO_VFS_FILE_ACCESS_READ
         || !retro_vfs_cdrom_parse_path(path, stream->cdrom))
      return;
   ext = path_get_extension(path);
#if defined(__linux__) && !defined(ANDROID)
   {
      char device[] = "/dev/sg1";
      device[7] = stream->cdrom->drive;
      stream->fp = (FILE*)fopen_utf8(device, "r+b");
      if (!stream->fp)
         return;
   }
#elif defined(_WIN32) && !defined(_XBOX)
   {
      char device[] = "\\\\.\\D:";
      device[4] = stream->cdrom->drive;
      stream->fh = CreateFileA(device, GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, NULL);
      if (stream->fh == INVALID_HANDLE_VALUE)
      {
         stream->fh = NULL;
         return;
      }
   }
#elif defined(__APPLE__)
   if (cdrom_macos_open(stream->cdrom->drive - '0', &stream->iokit_plugin,
            &stream->iokit_mmc, &stream->fd) != 0)
      return;
#else
   return;
#endif
   if (stream->cdrom->device_only)
      return;
   if (strcmp(ext, "iso") == 0)
   {
      uint64_t blocks = 0;
      uint32_t size = 0;
      if (cdrom_get_capacity(stream, &blocks, &size) || size != 2048)
         goto error;
      stream->cdrom->logical_blocks = true;
      stream->cdrom->disc_bytes = blocks * size;
      stream->cdrom->cache = cdrom_cache_get(stream->cdrom->drive);
      if (stream->cdrom->cache && !cdrom_cache_same(stream->cdrom->cache,
               stream->cdrom->disc_bytes, NULL, NULL, NULL, 0))
         cdrom_cache_drop(stream);
      return;
   }
   stream->cdrom->toc = (cdrom_toc_t*)calloc(1, sizeof(*stream->cdrom->toc));
   if (!stream->cdrom->toc)
      goto error;
   if (!retro_vfs_cdrom_known(stream))
   {
      uint8_t *raw_toc;
      if (cdrom_write_cue(stream,
               &stream->cdrom->cue_buf, &stream->cdrom->cue_len,
               stream->cdrom->drive, &stream->cdrom->toc->num_tracks,
               stream->cdrom->toc))
         goto error;
      cdrom_get_timeouts(stream, &stream->cdrom->toc->timeouts);
      raw_toc = (uint8_t*)calloc(1, CDROM_CACHE_TOC);
      if (raw_toc && !cdrom_read_subq(stream, raw_toc, CDROM_CACHE_TOC)
            && (stream->cdrom->cache = cdrom_cache_get(stream->cdrom->drive))
            && !cdrom_cache_same(stream->cdrom->cache, 0, raw_toc,
               stream->cdrom->toc, stream->cdrom->cue_buf,
               stream->cdrom->cue_len))
         cdrom_cache_drop(stream);
      free(raw_toc);
   }
   if (stream->cdrom->cur_track > stream->cdrom->toc->num_tracks)
      goto error;
   if (strcmp(ext, "bin") == 0)
   {
      free(stream->cdrom->cue_buf);
      stream->cdrom->cue_buf = NULL;
      stream->cdrom->cue_len = 0;
   }
   track = &stream->cdrom->toc->track[stream->cdrom->cur_track - 1];
   origin = track->audio ? track->lba_start : track->lba;
   stream->cdrom->cur_lba = origin;
   cdrom_lba_to_msf(origin, &stream->cdrom->cur_min,
         &stream->cdrom->cur_sec, &stream->cdrom->cur_frame);
   return;
error:
   retro_vfs_file_close_cdrom(stream);
}

int retro_vfs_file_close_cdrom(libretro_vfs_implementation_file *stream)
{
   int rv = 0;
   if (stream->cdrom)
   {
#ifdef HAVE_THREADS
      /* (its thread has the device) */
      cdrom_ahead_free(stream->cdrom->ahead);
      stream->cdrom->ahead = NULL;
#endif
      cdrom_cache_drop(stream);
   }
#if defined(_WIN32) && !defined(_XBOX)
   if (stream->fh && stream->fh != INVALID_HANDLE_VALUE
         && (!stream->cdrom || !stream->cdrom->media_changed))
   {
      unsigned agid;
      /* Release only native sessions established on this control handle.
       * This also retries cleanup when a preceding CSS release failed. */
      for (agid = 0; agid < 4; agid++)
         if (stream->dvd_native_agids & (1U << agid))
         {
            ULONG session = agid;
            DWORD actual = 0;
            if (!DeviceIoControl(stream->fh, VFS_CDROM_IOCTL_DVD_END_SESSION,
                     &session, sizeof(session), NULL, 0, &actual, NULL))
               rv = -1;
         }
      stream->dvd_native_agids = 0;
   }
   if (!stream->fh || stream->fh == INVALID_HANDLE_VALUE || !CloseHandle(stream->fh))
      rv = -1;
   stream->fh = NULL;
#elif defined(__APPLE__)
   if (!stream->iokit_mmc)
      rv = -1;
   else
      cdrom_macos_close(stream->iokit_plugin, stream->iokit_mmc, stream->fd);
   stream->iokit_plugin = NULL;
   stream->iokit_mmc = NULL;
   stream->fd = -1;
#else
   if (!stream->fp || fclose(stream->fp))
      rv = -1;
   stream->fp = NULL;
#endif
   if (stream->cdrom)
   {
      free(stream->cdrom->toc);
      stream->cdrom->toc = NULL;
      free(stream->cdrom->cue_buf);
      stream->cdrom->cue_buf = NULL;
      stream->cdrom->cue_len = 0;
      stream->cdrom->last_frame_valid = false;
   }
   return rv;
}

int64_t retro_vfs_file_tell_cdrom(libretro_vfs_implementation_file *stream)
{
   const char *ext = NULL;
   if (!stream)
      return -1;

   if (stream->cdrom->logical_blocks || stream->cdrom->device_only)
      return stream->cdrom->byte_pos;

   ext = path_get_extension(stream->orig_path);

   if (     (ext[0] == 'c' || ext[0] == 'C')
         && (ext[1] == 'u' || ext[1] == 'U')
         && (ext[2] == 'e' || ext[2] == 'E')
         &&  ext[3] == '\0')
   {
#ifdef CDROM_DEBUG
      printf("[CDROM] (cue) Tell: Path %s Position %" PRIu64 "\n", stream->orig_path, stream->cdrom->byte_pos);
      fflush(stdout);
#endif
      return stream->cdrom->byte_pos;
   }
   else if ( (ext[0] == 'b' || ext[0] == 'B')
         &&  (ext[1] == 'i' || ext[1] == 'I')
         &&  (ext[2] == 'n' || ext[2] == 'N')
         &&   ext[3] == '\0')
   {
#ifdef CDROM_DEBUG
      printf("[CDROM] (bin) Tell: Path %s Position %" PRId64 "\n", stream->orig_path, stream->cdrom->byte_pos);
      fflush(stdout);
#endif
      return stream->cdrom->byte_pos;
   }

   return -1;
}

int64_t retro_vfs_file_read_cdrom(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len)
{
   int rv;
   const char *ext = path_get_extension(stream->orig_path);
   const cdrom_toc_t *toc = retro_vfs_file_get_cdrom_toc(stream);
   if (!len)
      return 0;
   if (stream->cdrom->cache
         && retro_atomic_load_acquire_int(&stream->cdrom->cache->cache_dead))
   {
      stream->cdrom->media_changed    = true;
      stream->cdrom->last_frame_valid = false;
   }
   if (stream->cdrom->media_changed)
   {
      stream->cdrom->io_error = true;
      return -1;
   }
   if (stream->cdrom->device_only)
   {
      if (len)
      {
         stream->cdrom->io_error = true;
         return -1;
      }
      return 0;
   }
   if (stream->cdrom->logical_blocks)
   {
      unsigned char *dst = (unsigned char*)s;
      uint64_t done = 0;
      uint64_t pos = (uint64_t)stream->cdrom->byte_pos;
      if (!len || pos >= stream->cdrom->disc_bytes)
         return 0;
      if (!s)
         return -1;
      if (len > stream->cdrom->disc_bytes - pos)
         len = stream->cdrom->disc_bytes - pos;
      if (len > SIZE_MAX)
         len = SIZE_MAX;
      while (done < len)
      {
         uint32_t lba = (uint32_t)(pos / 2048);
         size_t skip = (size_t)(pos % 2048);
         size_t n;
         if (stream->cdrom->cache
               && (pos % CDROM_CACHE_SLOT || len - done < CDROM_CACHE_SLOT))
         {
            /* all but whole blocks, which go to where they are wanted */
            const unsigned block = (unsigned)(pos / CDROM_CACHE_SLOT);
            const uint64_t left  = stream->cdrom->disc_bytes / 2048
               - (uint64_t)block * CDROM_CACHE_FULL;
            n = cdrom_cache_read(stream, block, block * CDROM_CACHE_FULL,
                  left < CDROM_CACHE_FULL ? (unsigned)left : CDROM_CACHE_FULL,
                  (size_t)(pos % CDROM_CACHE_SLOT), dst + (size_t)done,
                  len - done < CDROM_CACHE_SLOT ? (size_t)(len - done) : CDROM_CACHE_SLOT);
            if (n)
            {
               done += n;
               pos  += n;
               continue;
            }
         }
         if (skip || len - done < 2048
               || (stream->cdrom->last_frame_valid
                  && stream->cdrom->last_frame_lba == lba))
         {
            if (!stream->cdrom->last_frame_valid
                  || stream->cdrom->last_frame_lba != lba)
            {
               stream->cdrom->last_frame_valid = false;
               if (cdrom_read_blocks(stream, lba, 1,
                        stream->cdrom->last_frame))
                  break;
               stream->cdrom->last_frame_lba = lba;
               stream->cdrom->last_frame_valid = true;
            }
            n = 2048 - skip;
            if (n > len - done)
               n = (size_t)(len - done);
            memcpy(dst + (size_t)done, stream->cdrom->last_frame + skip, n);
         }
         else
         {
            uint32_t blocks = (uint32_t)((len - done) / 2048 > 32
                  ? 32 : (len - done) / 2048);
            n = (size_t)blocks * 2048;
            if (cdrom_read_blocks(stream, lba, blocks, dst + (size_t)done))
               break;
         }
         done += n;
         pos  += n;
      }
      stream->cdrom->byte_pos += (int64_t)done;
      if (done != len)
      {
         stream->cdrom->io_error = true;
         stream->cdrom->last_frame_valid = false;
         if (!done)
            return -1;
      }
      return (int64_t)done;
   }

   if (     (ext[0] == 'c' || ext[0] == 'C')
         && (ext[1] == 'u' || ext[1] == 'U')
         && (ext[2] == 'e' || ext[2] == 'E')
         &&  ext[3] == '\0')
   {
      /* Guard against byte_pos being outside the cue buffer (can
       * happen after a seek -- seek does not clamp).  Treat as
       * end-of-file. */
      if (     stream->cdrom->byte_pos < 0
            || (size_t)stream->cdrom->byte_pos >= stream->cdrom->cue_len)
         return 0;
      /* Clamp len against the remaining bytes using unsigned
       * subtraction.  Computing (byte_pos + len) and comparing
       * against cue_len wraps uint64_t when len is attacker-
       * controlled.  The -1 preserves legacy behaviour of stopping
       * one byte before cue_len so consumers that rely on the cue
       * buffer being NUL-terminated don't re-read the terminator. */
      {
         size_t remaining = stream->cdrom->cue_len
                          - (size_t)stream->cdrom->byte_pos;
         if (remaining > 0)
            remaining -= 1;
         if (len > (uint64_t)remaining)
            len = (uint64_t)remaining;
      }
#ifdef CDROM_DEBUG
      printf(
            "[CDROM] Read: Reading %" PRIu64 " bytes from cuesheet starting at %" PRIu64 "...\n",
            len,
            stream->cdrom->byte_pos);
      fflush(stdout);
#endif
      memcpy(s, stream->cdrom->cue_buf + stream->cdrom->byte_pos, (size_t)len);
      stream->cdrom->byte_pos += len;

      return (int64_t)len;
   }
   else if ( (ext[0] == 'b' || ext[0] == 'B')
         &&  (ext[1] == 'i' || ext[1] == 'I')
         &&  (ext[2] == 'n' || ext[2] == 'N')
         &&   ext[3] == '\0')
   {
      unsigned char min    = 0;
      unsigned char sec    = 0;
      unsigned char frame  = 0;
      unsigned char rmin   = 0;
      unsigned char rsec   = 0;
      unsigned char rframe = 0;
      size_t skip          = stream->cdrom->byte_pos % 2352;

      /* Guard against cur_track == 0 (would index track[-1]) and
       * against an out-of-range byte_pos.  cur_track can become
       * 0 via a crafted VFS path like "driveN-track00.bin" unless
       * the parser rejects it (see retro_vfs_file_open_cdrom). */
      if (!toc || stream->cdrom->cur_track == 0
            || stream->cdrom->cur_track > toc->num_tracks)
         return -1;
      {
         size_t track_bytes =
            toc->track[stream->cdrom->cur_track - 1].track_bytes;
         if (     stream->cdrom->byte_pos < 0
               || (size_t)stream->cdrom->byte_pos >= track_bytes)
            return 0;
         /* Clamp len against remaining bytes using unsigned
          * subtraction.  Computing (byte_pos + len) first is a
          * uint64_t wrap hazard when len is attacker-controlled. */
         {
            size_t remaining = track_bytes - (size_t)stream->cdrom->byte_pos;
            if (len > (uint64_t)remaining)
               len = (uint64_t)remaining;
         }
      }

      cdrom_lba_to_msf(stream->cdrom->cur_lba, &min, &sec, &frame);
      cdrom_lba_to_msf(stream->cdrom->cur_lba 
            - toc->track[stream->cdrom->cur_track - 1].lba,
            &rmin, &rsec, &rframe);

      (void)skip;
#ifdef CDROM_DEBUG
      printf(
            "[CDROM] Read: Reading %" PRIu64 " bytes from %s starting at byte offset %" PRIu64 " (rMSF %02u:%02u:%02u aMSF %02u:%02u:%02u) (LBA %u) skip %" PRIu64 "...\n",
            len,
            stream->orig_path,
            stream->cdrom->byte_pos,
            (unsigned)rmin,
            (unsigned)rsec,
            (unsigned)rframe,
            (unsigned)min,
            (unsigned)sec,
            (unsigned)frame,
            stream->cdrom->cur_lba,
            skip);
      fflush(stdout);
#endif

      {
         const cdrom_track_t *track = &toc->track[stream->cdrom->cur_track - 1];
         const unsigned origin = track->audio ? track->lba_start : track->lba;
         const int64_t begin = stream->cdrom->byte_pos;
         uint8_t *dst = (uint8_t*)s;
         size_t done = 0;

         rv = 0;
         while (done < len && !rv)
         {
            const int64_t pos = begin + (int64_t)done;
            int64_t n = 0;
#ifdef HAVE_THREADS
            if (track->audio)
            {
               if (!stream->cdrom->ahead)
                  stream->cdrom->ahead = cdrom_ahead_new(stream, track, pos);
               else if ((n = vfs_prefetch_read(stream->cdrom->ahead->p,
                           (uint64_t)pos, dst + done, (size_t)len - done)) < 0)
                  n = 0;
            }
#endif
            if (!n)
               n = (int64_t)cdrom_cache_read_track(stream, track, pos,
                     dst + done, (size_t)len - done);
            if (!n)
            {
               /* to the end of the block, sector by sector */
               const size_t block = CDROM_FRAMES_MAX * 2352;
               n = (int64_t)(block - (size_t)(pos % (int64_t)block));
               if (n > (int64_t)(len - done))
                  n = (int64_t)(len - done);
               cdrom_lba_to_msf(origin + (unsigned)(pos / 2352),
                     &min, &sec, &frame);
               rv = cdrom_read(stream, &stream->cdrom->toc->timeouts, min, sec,
                     frame, dst + done, (size_t)n, (size_t)(pos % 2352));
            }
            done += (size_t)n;
         }
      }

      if (rv)
      {
#ifdef CDROM_DEBUG
         printf("[CDROM] Failed to read %" PRIu64 " bytes from CD.\n", len);
         fflush(stdout);
#endif
         stream->cdrom->io_error = true;
         return -1;
      }

      stream->cdrom->byte_pos += len;
      stream->cdrom->cur_lba   = 
         (toc->track[stream->cdrom->cur_track - 1].audio
          ? toc->track[stream->cdrom->cur_track - 1].lba_start
          : toc->track[stream->cdrom->cur_track - 1].lba)
         + (unsigned)(stream->cdrom->byte_pos / 2352);

      cdrom_lba_to_msf(stream->cdrom->cur_lba,
            &stream->cdrom->cur_min,
            &stream->cdrom->cur_sec,
            &stream->cdrom->cur_frame);

#ifdef CDROM_DEBUG
      printf(
            "[CDROM] read %" PRIu64 " bytes, position is now: %" PRIu64 " (MSF %02u:%02u:%02u) (LBA %u)\n",
            len,
            stream->cdrom->byte_pos,
            (unsigned)stream->cdrom->cur_min,
            (unsigned)stream->cdrom->cur_sec,
            (unsigned)stream->cdrom->cur_frame,
            cdrom_msf_to_lba(
               stream->cdrom->cur_min,
               stream->cdrom->cur_sec,
               stream->cdrom->cur_frame)
            );
      fflush(stdout);
#endif

      return len;
   }

   return 0;
}

int retro_vfs_file_error_cdrom(libretro_vfs_implementation_file *stream)
{
   return stream && stream->cdrom && stream->cdrom->io_error ? 1 : 0;
}

const vfs_cdrom_t* retro_vfs_file_get_cdrom_position(
      const libretro_vfs_implementation_file *stream)
{
   return stream->cdrom;
}
