/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <streams/rdvd_disc.h>
#include <streams/file_stream.h>
#include <streams/cdfs_file.h>
#include <formats/rdvd_ifo.h>
#include <formats/rdvd_keycheck.h>
#include <file/file_path.h>
#include <compat/strl.h>
#include <string/stdstring.h>
#ifdef HAVE_CDROM
#include <cdrom/cdrom.h>
#include <vfs/vfs_implementation.h>
#ifdef HAVE_CRYPTO
#include <crypto/kdf.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#endif

typedef struct rdvd_disc_file
{
   RFILE *plain;
   cdfs_file_t iso;
   uint64_t size;
   uint8_t key[5];
   bool key_valid;
   char name[1024];
} rdvd_disc_file_t;
#define RDVD_DISC_KEYS 64
struct rdvd_disc
{
   cdfs_track_t *track;
   rdvd_disc_file_t files[9], metadata;
   uint64_t sizes[9], position, remaining;
   uint8_t *vmg_data, *vts_data;
   rdvd_ifo_t vmg, vts;
   rdvd_chapter_t program;
   rdvd_vob_map_t map;
   rdvd_disc_info_t info;
   rdvd_css_t *css;
   rdvd_keycheck_t *checker;
   uint8_t keys[RDVD_DISC_KEYS][5];
   unsigned key_count;
   uint8_t domain_keys[200][5];
   bool domain_key_valid[200];
   rdvd_disc_key_provider_t key_provider;
   rdvd_disc_cancel_t cancel;
   void *key_opaque, *cancel_opaque;
   uint8_t *carry;
   rdvd_disc_file_t *carry_file;
   uint64_t carry_sector;
   enum rdvd_disc_error error;
   unsigned cell, loaded_vts, route_domain, route_set;
   bool raw, failed, discontinuity, explicit_route, ended, carry_valid;
   bool files_open, css_attempted, css_ready;
   bool keys_discovered;
#ifdef HAVE_CDROM
   libretro_vfs_implementation_file *control;
#endif
   char directory[1024], path[1024], device_path[1024];
};
static void rdvd_file_close(rdvd_disc_file_t *f)
{
   if (f->plain)
      filestream_close(f->plain);
   cdfs_close_file(&f->iso);
   memset(f, 0, sizeof(*f));
}
static bool rdvd_file_open(rdvd_disc_t *d, rdvd_disc_file_t *f,
                           const char *name)
{
   int64_t size;
   rdvd_file_close(f);
   if (d->track)
   {
      strlcpy(d->path, "VIDEO_TS\\", sizeof(d->path));
      if (strlcat(d->path, name, sizeof(d->path)) >= sizeof(d->path) ||
          !cdfs_open_file(&f->iso, d->track, d->path))
         return false;
      size = cdfs_get_size(&f->iso);
   }
   else
   {
      strlcpy(d->path, d->directory, sizeof(d->path));
      if (strlcat(d->path, name, sizeof(d->path)) >= sizeof(d->path))
         return false;
      f->plain = filestream_open(d->path, RETRO_VFS_FILE_ACCESS_READ, 0);
      if (!f->plain)
         return false;
      size = filestream_get_size(f->plain);
   }
   if (size <= 0)
   {
      rdvd_file_close(f);
      return false;
   }
   f->size = (uint64_t)size;
   strlcpy(f->name, name, sizeof(f->name));
   return true;
}
static int64_t rdvd_file_read(rdvd_disc_file_t *f, uint64_t at, void *buffer,
                              size_t bytes)
{
   if (at > f->size || bytes > f->size - at)
      return -1;
   if (f->plain)
   {
      if (filestream_seek(f->plain, (int64_t)at,
                          RETRO_VFS_SEEK_POSITION_START) < 0)
         return -1;
      return filestream_read(f->plain, buffer, bytes);
   }
   if (cdfs_seek(&f->iso, (int64_t)at, SEEK_SET) < 0)
      return -1;
   return cdfs_read_file(&f->iso, buffer, bytes);
}
static bool rdvd_disc_ifo(rdvd_disc_t *d, unsigned set, enum rdvd_ifo_kind kind,
                          uint8_t **data, rdvd_ifo_t *view)
{
   unsigned backup;
   char name[13];
   free(*data);
   *data = NULL;
   memset(view, 0, sizeof(*view));
   for (backup = 0; backup < 2; backup++)
   {
      uint8_t *bytes;
      size_t size;
      if (!rdvd_file_name(set, 0, backup ? RDVD_FILE_BUP : RDVD_FILE_IFO, name,
                          sizeof(name)) ||
          !rdvd_file_open(d, &d->metadata, name))
         continue;
      if (d->metadata.size > 4 * 1024 * 1024)
      {
         rdvd_file_close(&d->metadata);
         continue;
      }
      size = (size_t)d->metadata.size;
      /* IFO table views borrow this retained management image. */
      bytes = (uint8_t *)malloc(size);
      if (!bytes)
      {
         rdvd_file_close(&d->metadata);
         return false;
      }
      if (rdvd_file_read(&d->metadata, 0, bytes, size) == (int64_t)size &&
          rdvd_ifo_select(bytes, size, NULL, 0, kind, view, NULL))
      {
         rdvd_file_close(&d->metadata);
         *data = bytes;
         return true;
      }
      rdvd_file_close(&d->metadata);
      free(bytes);
   }
   return false;
}
bool rdvd_disc_ifo_view(void *opaque, unsigned set, rdvd_ifo_t *view)
{
   rdvd_disc_t *d = (rdvd_disc_t *)opaque;
   if (view)
      memset(view, 0, sizeof(*view));
   if (!d || !view || d->raw || set > 99)
      return false;
   if (!set)
   {
      *view = d->vmg;
      return view->data != NULL;
   }
   if (set > d->vmg.title_sets)
      return false;
   if (d->loaded_vts != set)
   {
      d->loaded_vts = 0;
      if (!rdvd_disc_ifo(d, set, RDVD_IFO_VTS, &d->vts_data, &d->vts))
      {
         d->error = RDVD_DISC_ERROR_METADATA;
         return false;
      }
      d->loaded_vts = set;
   }
   *view = d->vts;
   return true;
}

enum rdvd_disc_error rdvd_disc_error(const rdvd_disc_t *d)
{
   return d ? d->error : RDVD_DISC_ERROR_IO;
}

void rdvd_disc_set_key_provider(rdvd_disc_t *d,
                                rdvd_disc_key_provider_t provider, void *opaque)
{
   unsigned i;
   if (!d)
      return;
   d->key_provider = provider;
   d->key_opaque = opaque;
   d->carry_valid = false;
   for (i = 0; i < 9; i++)
      d->files[i].key_valid = false;
   if (d->error == RDVD_DISC_ERROR_CSS)
   {
      d->failed = false;
      d->error = RDVD_DISC_ERROR_NONE;
   }
}

void rdvd_disc_set_cancel(rdvd_disc_t *d, rdvd_disc_cancel_t cancel,
                          void *opaque)
{
   if (!d)
      return;
   d->cancel = cancel;
   d->cancel_opaque = opaque;
}

static bool rdvd_cancelled(rdvd_disc_t *d)
{
   if (d->cancel && d->cancel(d->cancel_opaque))
   {
      d->error = RDVD_DISC_ERROR_CANCELLED;
      return true;
   }
   return false;
}
void rdvd_disc_close(rdvd_disc_t *d)
{
   unsigned i;
   if (!d)
      return;
   for (i = 0; i < 9; i++)
      rdvd_file_close(&d->files[i]);
   rdvd_file_close(&d->metadata);
   rdvd_css_free(d->css);
   rdvd_keycheck_free(d->checker);
#ifdef HAVE_CDROM
   if (d->control)
      retro_vfs_file_close_impl(d->control);
#endif
   if (d->track)
      cdfs_close_track(d->track);
   free(d->vmg_data);
   free(d->vts_data);
   free(d->carry);
   memset(d->keys, 0, sizeof(d->keys));
   memset(d->domain_keys, 0, sizeof(d->domain_keys));
   free(d);
}
const rdvd_disc_info_t *rdvd_disc_info(const rdvd_disc_t *d)
{
   return d && !d->failed ? &d->info : NULL;
}
static bool rdvd_disc_audio(rdvd_disc_t *d)
{
   unsigned i, count = d->vts.data[0x203];
   d->info.audio_known = true;
   d->info.audio_kind = RDVD_PACKET_NONE;
   d->info.audio_index = 0;
   if (count > 8)
      return false;
   for (i = 0; i < count; i++)
   {
      unsigned control = d->program.pgc.data[12 + 2 * i];
      unsigned format, index;
      if (!(control & 0x80))
         continue;
      index = control & 0x7f;
      if (index > 7)
         return false;
      format = d->vts.data[0x204 + 8 * i] >> 5;
      if (format == 0 || format == 4
#ifdef HAVE_RDTS_DECODER
          || format == 6
#endif
          )
      {
         d->info.audio_kind = format == 0 ? RDVD_PACKET_AC3 :
               format == 4 ? RDVD_PACKET_LPCM : RDVD_PACKET_DTS;
         d->info.audio_index = index;
         return true;
      }
      d->info.audio_kind = RDVD_DISC_AUDIO_UNSUPPORTED;
   }
   return true;
}
static bool rdvd_disc_cell(rdvd_disc_t *d, bool transition)
{
   rdvd_cell_t cell;
   rdvd_vob_range_t range;
   unsigned i;
   if (!rdvd_pgc_cell_read(&d->program.pgc, d->cell, &cell) ||
       cell.block_type || cell.interleaved || cell.still_time ||
       cell.command_number ||
       !rdvd_vob_cell_range(&d->map, &d->program.pgc, d->cell, &range))
      return false;
   d->discontinuity =
       d->discontinuity ||
       (transition && (d->position != range.offset || cell.stc_discontinuity));
   d->position = range.offset;
   d->remaining = range.bytes;
   if (transition)
   {
      d->carry_valid = false;
      for (i = 0; i < d->map.segments; i++)
         d->files[i].key_valid = false;
   }
   return true;
}
bool rdvd_disc_select(rdvd_disc_t *d, unsigned title, unsigned chapter)
{
   rdvd_title_t selected;
   rdvd_ifo_t view;
   char name[13];
   unsigned i, count = 0;
   if (!d || d->failed || d->raw || !title || !chapter)
      return false;
   d->failed = true;
   for (i = 0; i < 9; i++)
      rdvd_file_close(&d->files[i]);
   if (!rdvd_ifo_title_read(&d->vmg, title, &selected) ||
       selected.angles != 1 || chapter > selected.chapters ||
       !rdvd_disc_ifo_view(d, selected.title_set, &view) ||
       !rdvd_ifo_chapter_read(&d->vts, selected.local_title, chapter,
                              &d->program))
      return false;
   for (i = 0; i < 9; i++)
   {
      if (!rdvd_file_name(selected.title_set, i + 1, RDVD_FILE_VOB, name,
                          sizeof(name)) ||
          !rdvd_file_open(d, &d->files[i], name))
         break;
      d->sizes[count++] = d->files[i].size;
   }
   if (!rdvd_vob_map_read(d->sizes, count, &d->map))
      return false;
   d->info.title = title;
   d->route_set = selected.title_set;
   d->route_domain = RDVD_NAV_TITLE;
   d->info.chapter = chapter;
   d->info.chapters = selected.chapters;
   d->cell = d->program.first_cell;
   d->discontinuity = false;
   d->explicit_route = d->ended = d->carry_valid = false;
   d->files_open = false;
   if (!rdvd_disc_audio(d))
      return false;
   if (!rdvd_disc_cell(d, false))
      return false;
   d->failed = false;
   return true;
}
rdvd_disc_t *rdvd_disc_open_navigation(const char *path)
{
   const char *ext;
   rdvd_disc_t *d;
   rdvd_title_t entry;
   if (!path || !*path || strlen(path) >= 1024)
      return NULL;
   d = (rdvd_disc_t *)calloc(1, sizeof(*d));
   if (!d)
      return NULL;
   d->carry = (uint8_t *)malloc(2048);
   if (!d->carry)
      goto error;
   d->explicit_route = true;
   d->info.physical = !strncmp(path, "cdrom://", 8);
   if (d->info.physical)
   {
      strlcpy(d->device_path, path, sizeof(d->device_path));
      path_remove_extension(d->device_path);
      if (strlcat(d->device_path, ".device", sizeof(d->device_path)) >=
          sizeof(d->device_path))
         goto error;
   }
   ext = path_get_extension(path);
   if (string_is_equal_noncase(ext, "iso") || !strncmp(path, "cdrom://", 8))
   {
      d->track = cdfs_open_data_track(path);
      if (!d->track)
         goto error;
      d->track->stream_sector_size = 2048;
      d->track->stream_sector_header_size = 0;
      /* Borrow an existing file slot for classification; no extra 2-KiB
       * cdfs sector cache on the worker stack. Explicit movie playback
       * remains possible on hybrid discs, but automatic routing must keep
       * PS2 SYSTEM.CNF content on its game path. */
      d->info.game_content = cdfs_open_file(&d->files[0].iso, d->track, "SYSTEM.CNF") != 0;
      cdfs_close_file(&d->files[0].iso);
   }
   else
   {
      strlcpy(d->directory, path, sizeof(d->directory));
      if (string_is_equal_noncase(ext, "ifo") ||
          string_is_equal_noncase(ext, "vob"))
         path_basedir(d->directory);
      else
      {
         size_t n = strlen(d->directory);
         if (n + 1 >= sizeof(d->directory))
            goto error;
         if (d->directory[n - 1] != '/' && d->directory[n - 1] != '\\')
         {
            d->directory[n] = '/';
            d->directory[n + 1] = 0;
         }
      }
      if (string_is_equal_noncase(ext, "vob"))
      {
         if (!rdvd_file_open(d, &d->files[0], path_basename(path)))
            goto error;
         d->sizes[0] = d->files[0].size;
         if (!rdvd_vob_map_read(d->sizes, 1, &d->map))
            goto error;
         d->raw = true;
         d->info.raw = true;
         d->remaining = d->sizes[0];
         d->info.titles = d->info.title = d->info.chapters = d->info.chapter =
             1;
         return d;
      }
   }
   if (!rdvd_disc_ifo(d, 0, RDVD_IFO_VMG, &d->vmg_data, &d->vmg))
      goto error;
   while (d->info.titles < 99 &&
          rdvd_ifo_title_read(&d->vmg, d->info.titles + 1, &entry))
      d->info.titles++;
   d->info.navavailable = true;
   return d;
error:
   rdvd_disc_close(d);
   return NULL;
}

rdvd_disc_t *rdvd_disc_open(const char *path, unsigned title, unsigned chapter)
{
   rdvd_disc_t *d;
   if (!title || !chapter)
      return NULL;
   d = rdvd_disc_open_navigation(path);
   if (!d)
      return NULL;
   if (d->raw ? title != 1 || chapter != 1
              : !rdvd_disc_select(d, title, chapter))
   {
      rdvd_disc_close(d);
      return NULL;
   }
   return d;
}

bool rdvd_disc_route(rdvd_disc_t *d, const rdvd_nav_location_t *location)
{
   unsigned i, count = 0, set;
   bool title;
   char name[13];
   uint64_t first, end;
   if (!d || d->failed || d->raw || !location)
      return false;
   if (location->domain > RDVD_NAV_TITLE ||
       location->first_sector > location->last_sector ||
       location->title_set > d->vmg.title_sets)
      goto error;
   title = location->domain == RDVD_NAV_TITLE;
   set = location->title_set;
   if ((location->domain <= RDVD_NAV_VMGM && set) ||
       (location->domain >= RDVD_NAV_VTS_MENU && !set))
      goto error;
   if (!d->files_open || d->route_domain != location->domain ||
       d->route_set != set)
   {
      for (i = 0; i < 9; i++)
         rdvd_file_close(&d->files[i]);
      d->carry_valid = d->files_open = false;
      for (i = 0; i < (title ? 9u : 1u); i++)
      {
         if (!rdvd_file_name(set, title ? i + 1 : 0, RDVD_FILE_VOB, name,
                             sizeof(name)) ||
             !rdvd_file_open(d, &d->files[i], name))
            break;
         d->sizes[count++] = d->files[i].size;
      }
      if (!rdvd_vob_map_read(d->sizes, count, &d->map))
         goto error;
      d->files_open = true;
      d->route_domain = location->domain;
      d->route_set = set;
   }
   first = (uint64_t)location->first_sector * 2048;
   end = ((uint64_t)location->last_sector + 1) * 2048;
   if (end > d->map.total_bytes)
      goto error;
   d->position = first;
   d->remaining = end - first;
   d->explicit_route = true;
   d->ended = d->discontinuity = d->carry_valid = false;
   d->info.title = location->title;
   d->info.chapter = location->chapter;
   d->error = RDVD_DISC_ERROR_NONE;
   /* File-local views expire here; the disc-owned verified CSS domain
    * cache survives cell changes and concatenated title-file transitions. */
   for (i = 0; i < d->map.segments; i++)
      d->files[i].key_valid = false;
   return true;
error:
   d->error = RDVD_DISC_ERROR_METADATA;
   d->failed = true;
   return false;
}

#ifdef HAVE_CDROM
static bool rdvd_entropy(uint8_t bytes[10])
{
#ifdef HAVE_CRYPTO
   return crypto_random_bytes(bytes, 10) == 0;
#elif defined(_WIN32)
   HMODULE module = LoadLibraryA("advapi32.dll");
   union
   {
      FARPROC generic;
      BOOLEAN(WINAPI *random)(PVOID, ULONG);
   } function;
   bool success = false;
   if (!module)
      return false;
   function.generic = GetProcAddress(module, "SystemFunction036");
   if (function.generic)
      success = function.random(bytes, 10) != 0;
   FreeLibrary(module);
   return success;
#else
   FILE *file = fopen("/dev/urandom", "rb");
   size_t count;
   if (!file)
      return false;
   count = fread(bytes, 1, 10, file);
   fclose(file);
   return count == 10;
#endif
}

static bool rdvd_css_transport(void *opaque, const uint8_t cdb[12],
                               enum rdvd_css_direction direction, void *data,
                               size_t bytes, size_t *transferred)
{
   rdvd_disc_t *d = (rdvd_disc_t *)opaque;
   enum cdrom_dvd_direction transfer;
   if (transferred)
      *transferred = 0;
   if (!transferred || !d->control ||
       (rdvd_cancelled(d) && !(cdb[0] == 0xa4 && (cdb[10] & 63) == 0x3f)))
      return false;
   switch (direction)
   {
   case RDVD_CSS_NONE:
      transfer = CDROM_DVD_NONE;
      break;
   case RDVD_CSS_READ:
      transfer = CDROM_DVD_READ;
      break;
   case RDVD_CSS_WRITE:
      transfer = CDROM_DVD_WRITE;
      break;
   default:
      return false;
   }
   return cdrom_dvd_command(d->control, cdb, transfer, data, bytes,
                            transferred) == 0 &&
          *transferred == bytes;
}

static bool rdvd_physical_key(rdvd_disc_t *d, uint32_t lba, uint8_t key[5])
{
   if (!d->info.physical || rdvd_cancelled(d))
      return false;
   if (!d->css_attempted)
   {
      uint8_t challenge[10];
      d->css_attempted = true;
      /* This metadata-only handle belongs to this movie session. Never
       * reinterpret a frontend's opaque filestream as a local VFS file. */
      d->control = retro_vfs_file_open_impl(d->device_path,
                                            RETRO_VFS_FILE_ACCESS_READ, 0);
      if (d->control && rdvd_entropy(challenge))
      {
         d->css = rdvd_css_new(rdvd_css_transport, d);
         if (d->css && rdvd_css_authenticate(d->css, challenge) &&
             rdvd_css_disc_key(d->css, NULL, 0))
            d->css_ready = true;
      }
      memset(challenge, 0, sizeof(challenge));
   }
   if (!d->css_ready || !rdvd_css_title_key(d->css, lba, key))
      return false;
   /* The transport's all-zero result denotes a clear title. It cannot
    * satisfy an actually scrambled sector; try verified recovery instead. */
   return (key[0] | key[1] | key[2] | key[3] | key[4]) != 0;
}
#endif

static bool rdvd_sector_encrypted(const uint8_t *sector)
{
   return rdvd_css_sector_encrypted(sector);
}
static void rdvd_remember_key(rdvd_disc_t *d, const uint8_t key[5])
{
   unsigned i;
   if (!(key[0] | key[1] | key[2] | key[3] | key[4]))
      return;
   for (i = 0; i < d->key_count; i++)
      if (!memcmp(d->keys[i], key, 5))
         return;
   if (d->key_count < RDVD_DISC_KEYS)
      memcpy(d->keys[d->key_count++], key, 5);
}
static bool rdvd_discover_keys(rdvd_disc_t *d, rdvd_disc_file_t *current)
{
   unsigned set, part, sector;
   uint8_t key[5];
   char name[13];
   if (d->keys_discovered || !d->vmg.title_sets)
      return true;
   d->keys_discovered = true;
   d->carry_valid = false;
   /* A first-play menu may precede the title that supplies a recoverable
    * key. Probe bounded prefixes without loading another VTS or invalidating
    * any borrowed IFO/PGC view. Cross-domain candidates still need proof. */
   for (set = 0; set <= d->vmg.title_sets; set++)
      for (part = 0; part < (set ? 10U : 1U); part++)
      {
         uint64_t count;
         if (rdvd_cancelled(d))
            goto failure;
         if (!rdvd_file_name(set, part, RDVD_FILE_VOB, name, sizeof(name))
               || !strcmp(current->name, name)
               || !rdvd_file_open(d, &d->metadata, name))
            continue;
         count = d->metadata.size / 2048;
         if (count > 256)
            count = 256;
         for (sector = 0; sector < count; sector++)
         {
            bool found = false;
            if (rdvd_cancelled(d))
               goto failure;
            if (rdvd_file_read(&d->metadata, (uint64_t)sector * 2048,
                     d->carry, 2048) != 2048)
            {
               d->error = RDVD_DISC_ERROR_IO;
               goto failure;
            }
            if (!rdvd_sector_encrypted(d->carry))
               continue;
#ifdef HAVE_CDROM
            if (d->info.physical && d->metadata.iso.first_sector >= 0
                  && (uint64_t)(unsigned)d->metadata.iso.first_sector + sector
                     <= 0xffffffffu)
               found = rdvd_physical_key(d,
                     (uint32_t)d->metadata.iso.first_sector + sector, key);
#endif
            if (found || rdvd_css_recover_sector_key(d->carry, key))
            {
               unsigned domain = set * 2 + (part ? 1 : 0);
               unsigned current_domain = d->route_set * 2
                     + (d->route_domain == RDVD_NAV_TITLE ? 1 : 0);
               rdvd_remember_key(d, key);
               if (d->domain_key_valid[domain]
                     && memcmp(d->domain_keys[domain], key, 5))
               {
                  d->error = RDVD_DISC_ERROR_CSS;
                  goto failure;
               }
               memcpy(d->domain_keys[domain], key, 5);
               d->domain_key_valid[domain] = true;
               if (domain == current_domain)
               {
                  memcpy(current->key, key, 5);
                  current->key_valid = true;
               }
               break;
            }
         }
         rdvd_file_close(&d->metadata);
      }
   memset(key, 0, sizeof(key));
   return true;
failure:
   memset(key, 0, sizeof(key));
   rdvd_file_close(&d->metadata);
   return false;
}
static uint64_t rdvd_key_range_sectors(rdvd_disc_t *d, rdvd_disc_file_t *f,
      uint64_t sector)
{
   uint64_t count;
   uint64_t base = 0, end = d->position + d->remaining;
   unsigned i;
   if (sector >= f->size / 2048)
      return 0;
   count = f->size / 2048 - sector;
   for (i = 0; i < d->map.segments && &d->files[i] != f; i++)
      base += d->sizes[i];
   if (i == d->map.segments || end <= base || (end - base) / 2048 <= sector)
      return 0;
   if (count > (end - base) / 2048 - sector)
      count = (end - base) / 2048 - sector;
   return count > 256 ? 256 : count;
}
typedef struct rdvd_key_reader
{
   rdvd_disc_t *disc;
   rdvd_disc_file_t *file;
} rdvd_key_reader_t;
static bool rdvd_key_read(void *opaque, uint32_t sector, uint8_t bytes[2048])
{
   rdvd_key_reader_t *reader = (rdvd_key_reader_t *)opaque;
   if (rdvd_cancelled(reader->disc))
      return false;
   if (rdvd_file_read(reader->file, (uint64_t)sector * 2048, bytes, 2048) != 2048)
   {
      reader->disc->error = RDVD_DISC_ERROR_IO;
      return false;
   }
   return true;
}
static bool rdvd_candidate_key(rdvd_disc_t *d, rdvd_disc_file_t *f,
      uint64_t sector)
{
   rdvd_key_reader_t reader;
   uint64_t count = rdvd_key_range_sectors(d, f, sector);
   unsigned i, found = RDVD_DISC_KEYS;
   if (!count || sector > 0xffffffffu || !d->key_count)
      return false;
   if (!d->checker && !(d->checker = rdvd_keycheck_new()))
   {
      d->error = RDVD_DISC_ERROR_CSS;
      return false;
   }
   reader.disc = d;
   reader.file = f;
   for (i = 0; i < d->key_count; i++)
   {
      uint64_t at;
      enum rdvd_keycheck_result result = RDVD_KEYCHECK_INVALID;
      for (at = 0; at < count; at++)
      {
         if (!rdvd_key_read(&reader, (uint32_t)(sector + at), d->carry))
            return false;
         if (rdvd_sector_encrypted(d->carry)
               && rdvd_css_check_sector_key(d->carry, d->keys[i]))
         {
            result = RDVD_KEYCHECK_VALID;
            break;
         }
      }
      if (result != RDVD_KEYCHECK_VALID)
         result = rdvd_keycheck_verify(d->checker,
               rdvd_key_read, &reader, d->keys[i], (uint32_t)sector,
               (unsigned)count, d->cancel, d->cancel_opaque);
      if (result == RDVD_KEYCHECK_IO || result == RDVD_KEYCHECK_CANCELLED)
      {
         d->error = result == RDVD_KEYCHECK_CANCELLED
               || d->error == RDVD_DISC_ERROR_CANCELLED
               ? RDVD_DISC_ERROR_CANCELLED : RDVD_DISC_ERROR_IO;
         return false;
      }
      if (result == RDVD_KEYCHECK_VALID)
      {
         if (found != RDVD_DISC_KEYS)
            return false;
         found = i;
      }
   }
   if (found == RDVD_DISC_KEYS)
      return false;
   memcpy(f->key, d->keys[found], 5);
   f->key_valid = true;
   return true;
}

static bool rdvd_recover_key(rdvd_disc_t *d, rdvd_disc_file_t *f,
                             uint64_t sector)
{
   uint64_t count = rdvd_key_range_sectors(d, f, sector);
   unsigned i;
   if (!count)
      return false;
   /* Keep local recovery bounded by the current route; a successful key
    * is retained for the standard VOB domain rather than rediscovered. */
   d->carry_valid = false;
   for (i = 0; i < count; i++)
   {
      if (rdvd_cancelled(d))
         return false;
      if (rdvd_file_read(f, (sector + i) * 2048, d->carry, 2048) != 2048)
      {
         d->error = RDVD_DISC_ERROR_IO;
         return false;
      }
      if (rdvd_sector_encrypted(d->carry) &&
          rdvd_css_recover_sector_key(d->carry, f->key))
      {
         f->key_valid = true;
         rdvd_remember_key(d, f->key);
         return true;
      }
   }
   return false;
}

static bool rdvd_movie_sector(rdvd_disc_t *d, rdvd_disc_file_t *f,
                              uint64_t sector, uint8_t *bytes)
{
   uint64_t address = sector;
   unsigned domain = d->raw ? 0 : d->route_set * 2
         + (d->route_domain == RDVD_NAV_TITLE ? 1 : 0);
   bool recovered = false, provided = false;
   if (!rdvd_sector_encrypted(bytes))
      return true;
   if (d->track)
   {
      if (f->iso.first_sector < 0)
         return false;
      address += (unsigned)f->iso.first_sector;
   }
   if (address > 0xffffffffu)
      return false;
   if (d->key_provider)
      provided = f->key_valid = d->key_provider(d->key_opaque, f->name, (uint32_t)address,
                                     d->track != NULL, f->key);
   if (!f->key_valid && domain < 200 && d->domain_key_valid[domain])
   {
      memcpy(f->key, d->domain_keys[domain], 5);
      f->key_valid = true;
   }
#ifdef HAVE_CDROM
   if (!f->key_valid)
   {
      f->key_valid = rdvd_physical_key(d, (uint32_t)address, f->key);
      if (f->key_valid)
         rdvd_remember_key(d, f->key);
   }
#endif
   if (!f->key_valid)
   {
      if (!rdvd_candidate_key(d, f, sector))
      {
         if (d->error == RDVD_DISC_ERROR_IO
               || d->error == RDVD_DISC_ERROR_CANCELLED)
            return false;
         if (!rdvd_recover_key(d, f, sector))
         {
            if (d->error == RDVD_DISC_ERROR_IO
                  || d->error == RDVD_DISC_ERROR_CANCELLED
                  || !rdvd_discover_keys(d, f)
                  || (!f->key_valid && !rdvd_candidate_key(d, f, sector)))
               return false;
         }
      }
      recovered = true;
   }
   if (recovered && bytes == d->carry &&
       rdvd_file_read(f, sector * 2048, bytes, 2048) != 2048)
   {
      d->error = RDVD_DISC_ERROR_IO;
      return false;
   }
   if (!provided && domain < 200)
   {
      memcpy(d->domain_keys[domain], f->key, 5);
      d->domain_key_valid[domain] = true;
   }
   return rdvd_css_unscramble(bytes, f->key);
}

static int64_t rdvd_movie_read(rdvd_disc_t *d, rdvd_disc_file_t *f, uint64_t at,
                               void *buffer, size_t bytes)
{
   uint8_t *output = (uint8_t *)buffer;
   size_t done = 0;
   while (done < bytes)
   {
      size_t n;
      uint64_t sector = at / 2048;
      unsigned offset = (unsigned)(at % 2048);
      if (rdvd_cancelled(d))
         return -1;
      if (!offset && bytes - done >= 2048)
      {
         int64_t got;
         size_t i;
         n = (bytes - done) & ~(size_t)2047;
         got = rdvd_file_read(f, at, output + done, n);
         if (got <= 0 || got > (int64_t)n || got % 2048)
         {
            d->error = RDVD_DISC_ERROR_IO;
            return -1;
         }
         n = (size_t)got;
         for (i = 0; i < n; i += 2048)
            if (!rdvd_movie_sector(d, f, sector + i / 2048, output + done + i))
               goto css_error;
      }
      else
      {
         if (!d->carry_valid || d->carry_file != f || d->carry_sector != sector)
         {
            d->carry_valid = false;
            if (rdvd_file_read(f, sector * 2048, d->carry, 2048) != 2048)
            {
               d->error = RDVD_DISC_ERROR_IO;
               return -1;
            }
            if (!rdvd_movie_sector(d, f, sector, d->carry))
               goto css_error;
            d->carry_file = f;
            d->carry_sector = sector;
            d->carry_valid = true;
         }
         n = 2048 - offset;
         if (n > bytes - done)
            n = bytes - done;
         memcpy(output + done, d->carry + offset, n);
      }
      at += n;
      done += n;
   }
   return (int64_t)done;
css_error:
   if (d->error == RDVD_DISC_ERROR_NONE)
      d->error = RDVD_DISC_ERROR_CSS;
   return -1;
}

static uint32_t rdvd_seek_u32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
          ((uint32_t)p[2] << 8) | p[3];
}

bool rdvd_disc_time_target(rdvd_disc_t *d, const rdvd_cell_t *cell,
      uint64_t ticks, uint32_t *sector)
{
   rdvd_ifo_span_t table;
   rdvd_vobu_map_t map;
   unsigned lo, hi, index;
   uint32_t first, last, best;
   uint8_t *bytes;
   bool success = false;
   if (!d || !cell || !sector || !d->explicit_route ||
       d->route_domain != RDVD_NAV_TITLE || cell->interleaved ||
       !rdvd_ifo_table_read(&d->vts, RDVD_IFO_TITLE_VOBUS, &table) ||
       !rdvd_vobu_map_read(table.data, table.size, &map) ||
       !rdvd_vobu_find_in_cell(&map, cell->first_sector, cell->first_sector,
          cell->last_sector, &first, &lo) ||
       !rdvd_vobu_find_in_cell(&map, cell->last_vobu_start, cell->first_sector,
          cell->last_sector, &last, &hi))
      return false;
   bytes = (uint8_t*)malloc(2048);
   if (!bytes) return false;
   best = first;
   hi++;
   while (lo < hi && !rdvd_cancelled(d))
   {
      rdvd_vob_span_t span;
      uint64_t elapsed = 0;
      size_t at;
      uint32_t candidate;
      bool found = false;
      index = lo + (hi - lo) / 2;
      candidate = rdvd_seek_u32(map.data + 4 + 4 * (size_t)index);
      if (!rdvd_vob_span_read(&d->map, (uint64_t)candidate * 2048, 2048, &span) ||
          span.bytes != 2048 || rdvd_movie_read(d, &d->files[span.segment - 1],
             span.file_offset, bytes, 2048) != 2048)
         goto done;
      for (at = 0; at + 6 < 2048; at++)
         if (!bytes[at] && !bytes[at+1] && bytes[at+2] == 1 && bytes[at+3] == 0xbf)
         {
            rdvd_packet_t packet;
            rdvd_nav_t nav;
            size_t length = ((size_t)bytes[at+4] << 8) | bytes[at+5];
            if (length <= 2048 - at - 6 &&
                rdvd_packet_read(0xbf, bytes + at + 6, length, &packet) &&
                packet.kind == RDVD_PACKET_PCI && packet.size >= 28 &&
                rdvd_nav_read(&packet, &nav) && nav.sector == candidate &&
                rdvd_time_read(packet.data + 24, &elapsed))
            { found = true; break; }
         }
      if (!found) goto done;
      if (elapsed <= ticks) { best = candidate; lo = index + 1; }
      else hi = index;
   }
   if (!rdvd_cancelled(d)) { *sector = best; success = true; }
done:
   free(bytes);
   return success;
}

int64_t rdvd_disc_read(rdvd_disc_t *d, void *buffer, size_t capacity)
{
   rdvd_vob_span_t span;
   if (!d || d->failed || (!buffer && capacity))
      return -1;
   if (!capacity)
      return 0;
   if (d->ended || rdvd_cancelled(d))
   {
      if (d->ended)
         return 0;
      goto error;
   }
   if (!d->remaining)
   {
      rdvd_title_t selected;
      if (d->raw || d->explicit_route)
         return 0;
      if (++d->cell > d->program.last_cell)
      {
         unsigned old_kind = d->info.audio_kind,
                  old_index = d->info.audio_index;
         if (d->info.chapter == d->info.chapters)
         {
            d->ended = true;
            return 0;
         }
         d->info.chapter++;
         if (!rdvd_ifo_title_read(&d->vmg, d->info.title, &selected) ||
             !rdvd_ifo_chapter_read(&d->vts, selected.local_title,
                                    d->info.chapter, &d->program))
            goto error;
         d->cell = d->program.first_cell;
         if (!rdvd_disc_audio(d))
            goto error;
         if (old_kind != d->info.audio_kind || old_index != d->info.audio_index)
            d->discontinuity = true;
      }
      if (!rdvd_disc_cell(d, true))
         goto error;
   }
   if (d->discontinuity)
   {
      d->discontinuity = false;
      return -2;
   }
   if (capacity > 65536)
      capacity = 65536;
   if (capacity > d->remaining)
      capacity = (size_t)d->remaining;
   if (!rdvd_vob_span_read(&d->map, d->position, capacity, &span))
      goto error;
   {
      int64_t n = rdvd_movie_read(d, &d->files[span.segment - 1],
                                  span.file_offset, buffer, (size_t)span.bytes);
      if (n <= 0 || (uint64_t)n > span.bytes)
         goto error;
      d->position += (uint64_t)n;
      d->remaining -= (uint64_t)n;
      return n;
   }
error:
   if (d->error == RDVD_DISC_ERROR_NONE)
      d->error = RDVD_DISC_ERROR_IO;
   d->failed = true;
   return -1;
}
