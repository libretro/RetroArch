/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <streams/rdvd_css_disc.h>
#include <formats/rdvd_css.h>
#include <formats/rdvd_keycheck.h>
#ifdef HAVE_CDROM
#include <streams/cdfs_file.h>
#include <formats/rdvd_ifo.h>
#include <cdrom/cdrom.h>
#include <vfs/vfs_implementation.h>
#include <file/file_path.h>
#include <compat/strl.h>
#include <memalign.h>
#ifdef HAVE_CRYPTO
#include <crypto/kdf.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#endif
#define RDVD_CSS_DISC_RANGES 1024
#define RDVD_CSS_DISC_DOMAINS 200
#define RDVD_CSS_DISC_KEYS 64
typedef struct rdvd_css_disc_entry
{
   uint32_t first_lba, last_lba;
   uint8_t key[5];
   bool known;
   bool independent, full_recovery;
   uint8_t checked_keys;
#ifdef RDVD_CSS_DISC_TEST_TRACE
   uint8_t origin_set, origin_title, origin_part;
#endif
} rdvd_css_disc_entry_t;
struct rdvd_css_disc
{
   size_t count;
   rdvd_css_disc_entry_t ranges[RDVD_CSS_DISC_RANGES];
};
static bool rdvd_css_disc_scrambled(const uint8_t *p)
{
   return rdvd_css_sector_encrypted(p);
}
static const rdvd_css_disc_entry_t *rdvd_css_disc_range(const rdvd_css_disc_t *d,
                                                       uint32_t lba)
{
   size_t lo = 0, hi = d->count;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      const rdvd_css_disc_entry_t *r = d->ranges + mid;
      if (lba < r->first_lba)
         hi = mid;
      else if (lba > r->last_lba)
         lo = mid + 1;
      else
         return r;
   }
   return NULL;
}
bool rdvd_css_disc_transform(const rdvd_css_disc_t *d, uint32_t first,
                             void *buffer, size_t bytes)
{
   size_t i, sectors = bytes / 2048;
   uint8_t *p = (uint8_t *)buffer;
   if (!d || (!p && bytes) || bytes % 2048 ||
       sectors > (uint64_t)0xffffffffu + 1 - first)
      return false;
   for (i = 0; i < sectors; i++)
      if (rdvd_css_disc_scrambled(p + i * 2048))
      {
         const rdvd_css_disc_entry_t *r =
             rdvd_css_disc_range(d, first + (uint32_t)i);
         if (!r || !r->known || !(r->key[0] | r->key[1] | r->key[2] | r->key[3] | r->key[4]))
            return false;
      }
   for (i = 0; i < sectors; i++)
      if (rdvd_css_disc_scrambled(p + i * 2048))
      {
         const rdvd_css_disc_entry_t *r =
             rdvd_css_disc_range(d, first + (uint32_t)i);
         if (!rdvd_css_unscramble(p + i * 2048, r->key))
            return false;
      }
   return true;
}
void rdvd_css_disc_free(rdvd_css_disc_t *d)
{
   if (d)
      memset(d, 0, sizeof(*d));
   free(d);
}
#ifdef HAVE_CDROM
typedef struct rdvd_css_disc_setup
{
   rdvd_css_disc_t *disc;
   cdfs_track_t *track;
   cdfs_file_t files[9], metadata;
   libretro_vfs_implementation_file *control;
   rdvd_css_t *css;
   rdvd_keycheck_t *checker;
   uint8_t keys[RDVD_CSS_DISC_KEYS][5];
   unsigned key_count;
   rdvd_css_disc_entry_t domains[RDVD_CSS_DISC_DOMAINS];
   unsigned domain_first[RDVD_CSS_DISC_DOMAINS];
   unsigned domain_parts[RDVD_CSS_DISC_DOMAINS];
   unsigned domain_count, active_domain;
   rdvd_css_disc_cancel_t cancel;
   void *opaque;
   enum rdvd_css_disc_error error;
   uint64_t cell_start[2], cell_end[2];
   unsigned title_sets;
   uint8_t sector[2048];
   uint8_t *sector_cache;
   uint32_t cache_first, cache_count, read_limit;
   unsigned file_count;
   bool authenticated, clear_disc;
} rdvd_css_disc_setup_t;
static bool rdvd_css_disc_cancelled(rdvd_css_disc_setup_t *s)
{
   if (s->cancel && s->cancel(s->opaque))
   {
      s->error = RDVD_CSS_DISC_CANCELLED;
      return true;
   }
   return false;
}
static bool rdvd_css_disc_command(void *opaque, const uint8_t cdb[12],
                                  enum rdvd_css_direction dir, void *data,
                                  size_t bytes, size_t *done)
{
   rdvd_css_disc_setup_t *s = (rdvd_css_disc_setup_t *)opaque;
   enum cdrom_dvd_direction direction;
   bool success;
   if (rdvd_css_disc_cancelled(s) && !(cdb[0] == 0xa4 && (cdb[10] & 63) == 63))
      return false;
   switch (dir)
   {
   case RDVD_CSS_NONE:
      direction = CDROM_DVD_NONE;
      break;
   case RDVD_CSS_READ:
      direction = CDROM_DVD_READ;
      break;
   case RDVD_CSS_WRITE:
      direction = CDROM_DVD_WRITE;
      break;
   default:
      return false;
   }
   success =
       cdrom_dvd_command(s->control, cdb, direction, data, bytes, done) == 0 &&
       *done == bytes;
#ifdef RDVD_CSS_DISC_TEST_TRACE
   fprintf(stderr, "CSS preflight MMC %02x format %02x bytes %lu result %u\n",
           cdb[0], cdb[0] == 0xad ? cdb[7] : cdb[10] & 63, (unsigned long)bytes,
           success ? 1U : 0U);
#endif
   return success;
}
static bool rdvd_css_disc_entropy(uint8_t bytes[10])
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
static bool rdvd_css_disc_open(rdvd_css_disc_setup_t *s, cdfs_file_t *f,
                               unsigned set, unsigned part,
                               enum rdvd_file_kind kind)
{
   char name[13], path[32];
   cdfs_close_file(f);
   if (set > 99 || part > 9 || (!set && part))
      return false;
   memcpy(name, set ? "VTS_00_0.IFO" : "VIDEO_TS.IFO", sizeof(name));
   if (set)
   {
      name[4] = (char)('0' + set / 10);
      name[5] = (char)('0' + set % 10);
      name[7] = (char)('0' + part);
   }
   memcpy(name + 9,
          kind == RDVD_FILE_VOB   ? "VOB"
          : kind == RDVD_FILE_BUP ? "BUP"
                                  : "IFO",
          3);
   strlcpy(path, "VIDEO_TS\\", sizeof(path));
   strlcat(path, name, sizeof(path));
   return cdfs_open_file(f, s->track, path);
}
static uint32_t rdvd_css_disc_u32(const uint8_t *p)
{
   return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 |
          p[3];
}
static bool rdvd_css_disc_metadata_read(rdvd_css_disc_setup_t *s,
                                        uint64_t offset, void *data,
                                        size_t bytes)
{
   if (rdvd_css_disc_cancelled(s))
      return false;
   if (cdfs_seek(&s->metadata, (int64_t)offset, SEEK_SET) < 0 ||
       cdfs_read_file(&s->metadata, data, bytes) != (int64_t)bytes)
   {
      s->error = RDVD_CSS_DISC_IO;
      return false;
   }
   return true;
}
static bool rdvd_css_disc_metadata(rdvd_css_disc_setup_t *s, unsigned set)
{
   unsigned backup, i, j, count = set ? 8 : 7, base = set ? 0xc8 : 0xc4;
   uint8_t header[256];
   uint64_t offsets[8], extent;
   for (backup = 0; backup < 2; backup++)
   {
      int64_t size;
      bool valid = true;
      if (!rdvd_css_disc_open(s, &s->metadata, set, 0,
                              backup ? RDVD_FILE_BUP : RDVD_FILE_IFO))
         continue;
      size = cdfs_get_size(&s->metadata);
      if (size < 2048 ||
          !rdvd_css_disc_metadata_read(s, 0, header, sizeof(header)) ||
          memcmp(header, set ? "DVDVIDEO-VTS" : "DVDVIDEO-VMG", 12))
         continue;
      extent = ((uint64_t)rdvd_css_disc_u32(header + 0x1c) + 1) * 2048;
      if (extent > (uint64_t)size || rdvd_css_disc_u32(header + 0x80) < 255 ||
          rdvd_css_disc_u32(header + 0x80) >= extent)
         continue;
      for (i = 0; i < count; i++)
      {
         offsets[i] = (uint64_t)rdvd_css_disc_u32(header + base + i * 4) * 2048;
         if (offsets[i] && (offsets[i] > extent || extent - offsets[i] < 8))
            valid = false;
      }
      if (!valid)
         continue;
      s->title_sets = (unsigned)header[0x3e] * 256 + header[0x3f];
      if (!set && (!s->title_sets || s->title_sets > 99))
         continue;
      for (i = 0; i < 2; i++)
      {
         s->cell_start[i] = set ? offsets[4 + i * 2] : (i ? 0 : offsets[5]);
         s->cell_end[i] = extent;
         for (j = 0; j < count; j++)
            if (offsets[j] > s->cell_start[i] && offsets[j] < s->cell_end[i])
               s->cell_end[i] = offsets[j];
      }
      return true;
   }
   if (s->error != RDVD_CSS_DISC_CANCELLED)
      s->error = RDVD_CSS_DISC_METADATA;
#ifdef RDVD_CSS_DISC_TEST_TRACE
   fprintf(stderr, "CSS metadata invalid: set %u\n", set);
#endif
   return false;
}
static int rdvd_css_disc_compare_range(const void *a, const void *b)
{
   const rdvd_css_disc_entry_t *x = (const rdvd_css_disc_entry_t *)a;
   const rdvd_css_disc_entry_t *y = (const rdvd_css_disc_entry_t *)b;
   return x->first_lba < y->first_lba ? -1 : x->first_lba > y->first_lba;
}
static bool rdvd_css_disc_check_read(void *opaque, uint32_t lba,
      uint8_t sector[2048]);
static bool rdvd_css_disc_physical(rdvd_css_disc_setup_t *s, uint32_t logical,
      uint32_t *physical, uint32_t *remaining)
{
   unsigned i, d = s->active_domain;
   if (d >= s->domain_count)
      return false;
   for (i = 0; i < s->domain_parts[d]; i++)
   {
      rdvd_css_disc_entry_t *r = s->disc->ranges + s->domain_first[d] + i;
      uint32_t size = r->last_lba - r->first_lba + 1;
      if (logical < size)
      {
         *physical = r->first_lba + logical;
         *remaining = size - logical;
         return true;
      }
      logical -= size;
   }
   return false;
}
static bool rdvd_css_disc_interval_key(rdvd_css_disc_setup_t *s,
      rdvd_css_disc_entry_t *r)
{
   uint32_t at, attempts = 0, physical, remaining;
   memset(r->key, 0, 5);
   if (s->clear_disc)
      return true;
   if (!rdvd_css_disc_physical(s, 0, &physical, &remaining))
      return false;
   if (s->authenticated && rdvd_css_title_key(s->css, physical, r->key)
         && (r->key[0] | r->key[1] | r->key[2] | r->key[3] | r->key[4]))
      return true;
   s->cache_count = 0;
   s->read_limit = r->last_lba;
   for (at = 0;; at++)
   {
      if (!rdvd_css_disc_check_read(s, at, s->sector))
         return false;
      if (rdvd_css_disc_scrambled(s->sector))
      {
         if (!attempts && s->authenticated
               && rdvd_css_disc_physical(s, at, &physical, &remaining)
               && rdvd_css_title_key(s->css, physical, r->key)
               && (r->key[0] | r->key[1] | r->key[2] | r->key[3] | r->key[4]))
            return true;
         if (rdvd_css_recover_sector_key(s->sector, r->key))
            return true;
         if (++attempts == 8)
            break;
      }
      if (at == r->last_lba)
      {
         r->full_recovery = true;
         if (!attempts)
            return true;
         break;
      }
   }
   s->error = RDVD_CSS_DISC_KEY;
   return false;
}
static bool rdvd_css_disc_remember(rdvd_css_disc_setup_t *s, const uint8_t key[5])
{
   unsigned i;
   if (!(key[0] | key[1] | key[2] | key[3] | key[4]))
      return true;
   for (i = 0; i < s->key_count; i++)
      if (!memcmp(s->keys[i], key, 5))
         return true;
   if (s->key_count == RDVD_CSS_DISC_KEYS)
   {
      s->error = RDVD_CSS_DISC_LIMIT;
      return false;
   }
   memcpy(s->keys[s->key_count++], key, 5);
   return true;
}
static bool rdvd_css_disc_check_read(void *opaque, uint32_t lba,
      uint8_t sector[2048])
{
   rdvd_css_disc_setup_t *s = (rdvd_css_disc_setup_t *)opaque;
   uint32_t physical, remaining;
   if (rdvd_css_disc_cancelled(s))
      return false;
   if (s->cache_count && lba >= s->cache_first
         && lba - s->cache_first < s->cache_count)
   {
      memcpy(sector, s->sector_cache + (size_t)(lba - s->cache_first) * 2048,
            2048);
      return true;
   }
   if (!s->sector_cache
         && !(s->sector_cache = (uint8_t *)memalign_alloc(4096, 32 * 2048)))
   {
      s->error = RDVD_CSS_DISC_MEMORY;
      return false;
   }
   if (lba > s->read_limit)
      return false;
   if (!rdvd_css_disc_physical(s, lba, &physical, &remaining))
   {
      s->error = RDVD_CSS_DISC_METADATA;
      return false;
   }
   s->cache_count = s->read_limit - lba >= 31 ? 32 : s->read_limit - lba + 1;
   if (s->cache_count > remaining)
      s->cache_count = remaining;
   s->cache_first = lba;
   /* The sector callback intentionally copies from this bounded setup-only
    * cache: one USB transfer per 32 sectors avoids per-sector IOCTL latency. */
   if (cdrom_read_blocks(s->control, physical, s->cache_count, s->sector_cache))
   {
      s->cache_count = 0;
      s->error = RDVD_CSS_DISC_IO;
      return false;
   }
   memcpy(sector, s->sector_cache, 2048);
   return true;
}
static bool rdvd_css_disc_candidate_key(rdvd_css_disc_setup_t *s,
      uint32_t first, uint32_t last, uint8_t key[5])
{
   uint64_t count = (uint64_t)last - first + 1;
   unsigned candidate, found = RDVD_CSS_DISC_KEYS;
   if (!s->key_count)
      goto missing;
   if (!s->checker && !(s->checker = rdvd_keycheck_new()))
   {
      s->error = RDVD_CSS_DISC_MEMORY;
      return false;
   }
   if (count > 256)
      count = 256;
   s->read_limit = first + (uint32_t)count - 1;
   s->cache_count = 0;
   for (candidate = 0; candidate < s->key_count; candidate++)
   {
      uint32_t sector;
      enum rdvd_keycheck_result result = RDVD_KEYCHECK_INVALID;
      for (sector = 0; sector < count; sector++)
      {
         if (!rdvd_css_disc_check_read(s, first + sector, s->sector))
            return false;
         if (rdvd_css_disc_scrambled(s->sector)
               && rdvd_css_check_sector_key(s->sector, s->keys[candidate]))
         {
            result = RDVD_KEYCHECK_VALID;
            break;
         }
      }
      if (result != RDVD_KEYCHECK_VALID)
         result = rdvd_keycheck_verify(s->checker,
               rdvd_css_disc_check_read, s, s->keys[candidate], first,
               (unsigned)count, s->cancel, s->opaque);
      if (result == RDVD_KEYCHECK_IO || result == RDVD_KEYCHECK_CANCELLED)
      {
         s->error = s->error == RDVD_CSS_DISC_MEMORY ? RDVD_CSS_DISC_MEMORY :
               result == RDVD_KEYCHECK_CANCELLED
               || s->error == RDVD_CSS_DISC_CANCELLED
               ? RDVD_CSS_DISC_CANCELLED : RDVD_CSS_DISC_IO;
         return false;
      }
      if (result == RDVD_KEYCHECK_VALID)
      {
         if (found != RDVD_CSS_DISC_KEYS)
            goto missing;
         found = candidate;
      }
   }
   if (found == RDVD_CSS_DISC_KEYS)
      goto missing;
   memcpy(key, s->keys[found], 5);
   return true;
missing:
   s->error = RDVD_CSS_DISC_KEY;
   return false;
}
static bool rdvd_css_disc_resolve(rdvd_css_disc_setup_t *s)
{
   for (;;)
   {
      size_t i;
      bool unresolved = false, retried = false;
      for (i = 0; i < s->domain_count; i++)
      {
         rdvd_css_disc_entry_t *r = s->domains + i;
         s->active_domain = (unsigned)i;
         if (!r->independent && r->checked_keys != s->key_count)
         {
            bool previously_known = r->known;
            if (rdvd_css_disc_candidate_key(s, r->first_lba, r->last_lba, r->key))
               r->known = true;
            else if (s->error != RDVD_CSS_DISC_KEY || previously_known)
               return false;
            r->checked_keys = (uint8_t)s->key_count;
         }
         if (!r->known)
            unresolved = true;
      }
      if (!unresolved)
         return true;
      for (i = 0; i < s->domain_count; i++)
      {
         rdvd_css_disc_entry_t *r = s->domains + i;
         uint64_t at, attempts = 0;
         s->active_domain = (unsigned)i;
         if (r->known || r->full_recovery)
            continue;
         retried = true;
         r->full_recovery = true;
         s->read_limit = r->last_lba;
         s->cache_count = 0;
         for (at = r->first_lba; at <= r->last_lba; at++)
         {
            if (!rdvd_css_disc_check_read(s, (uint32_t)at, s->sector))
               return false;
            if (rdvd_css_disc_scrambled(s->sector))
            {
               if (rdvd_css_recover_sector_key(s->sector, r->key))
               {
                  r->known = r->independent = true;
                  if (!rdvd_css_disc_remember(s, r->key))
                     return false;
                  break;
               }
               if (++attempts == 256)
                  break;
            }
            if (at == r->last_lba && !attempts)
               r->known = r->independent = true;
         }
         /* A newly discovered key must revisit earlier unresolved cells
          * before another expensive range search. Each full search runs once. */
         if (r->known)
            break;
      }
      if (!retried)
      {
#ifdef RDVD_CSS_DISC_TEST_TRACE
         for (i = 0; i < s->domain_count; i++)
            if (!s->domains[i].known)
               fprintf(stderr, "CSS unresolved set %u title %u part %u LBA %lu..%lu candidates %u\n",
                     s->domains[i].origin_set,
                     s->domains[i].origin_title,
                     s->domains[i].origin_part,
                     (unsigned long)s->domains[i].first_lba,
                     (unsigned long)s->domains[i].last_lba, s->key_count);
#endif
         s->error = RDVD_CSS_DISC_KEY;
         return false;
      }
   }
}
static bool rdvd_css_disc_domain(rdvd_css_disc_setup_t *s, unsigned set,
      bool title)
{
   uint8_t header[8];
   uint64_t start = s->cell_start[title ? 1 : 0], total = 0;
   unsigned i, first = (unsigned)s->disc->count;
   rdvd_css_disc_entry_t *domain;
   if (s->domain_count == RDVD_CSS_DISC_DOMAINS)
      goto limit;
   for (i = 0; i < 9; i++)
      cdfs_close_file(s->files + i);
   s->file_count = 0;
   for (i = 0; i < (title ? 9U : 1U); i++)
   {
      int64_t bytes;
      uint64_t sectors;
      rdvd_css_disc_entry_t *extent;
      if (!rdvd_css_disc_open(s, s->files + i, set, title ? i + 1 : 0, RDVD_FILE_VOB))
         break;
      bytes = cdfs_get_size(s->files + i);
      if (!bytes)
      {
         cdfs_close_file(s->files + i);
         break;
      }
      if (bytes < 0 || bytes % 2048 || s->files[i].first_sector < 0)
         goto metadata;
      sectors = (uint64_t)bytes / 2048;
      if (sectors > 0xffffffffu - total
            || sectors - 1 > 0xffffffffu - (unsigned)s->files[i].first_sector)
         goto metadata;
      if (s->disc->count == RDVD_CSS_DISC_RANGES)
         goto limit;
      extent = s->disc->ranges + s->disc->count++;
      extent->first_lba = (uint32_t)s->files[i].first_sector;
      extent->last_lba = extent->first_lba + (uint32_t)sectors - 1;
      total += sectors;
      s->file_count++;
   }
   if (!s->file_count)
   {
      if (!start)
         return true;
      if (rdvd_css_disc_metadata_read(s, start, header, 8)
            && rdvd_css_disc_u32(header + 4) == 7 && !header[0] && !header[1])
         return true;
      goto metadata;
   }
   domain = s->domains + s->domain_count;
   domain->first_lba = 0;
   domain->last_lba = (uint32_t)total - 1;
#ifdef RDVD_CSS_DISC_TEST_TRACE
   domain->origin_set = (uint8_t)set;
   domain->origin_title = title ? 1 : 0;
#endif
   s->domain_first[s->domain_count] = first;
   s->domain_parts[s->domain_count] = s->file_count;
   s->active_domain = s->domain_count++;
   domain->known = rdvd_css_disc_interval_key(s, domain);
   domain->independent = domain->known;
   if (domain->known)
      return rdvd_css_disc_remember(s, domain->key);
   if (s->error != RDVD_CSS_DISC_KEY)
      return false;
   memset(domain->key, 0, 5);
   s->error = RDVD_CSS_DISC_OK;
   return true;
limit:
   s->error = RDVD_CSS_DISC_LIMIT;
   return false;
metadata:
   if (s->error != RDVD_CSS_DISC_CANCELLED)
      s->error = RDVD_CSS_DISC_METADATA;
   return false;
}
static bool rdvd_css_disc_publish(rdvd_css_disc_setup_t *s)
{
   unsigned d, part;
   size_t i;
   for (d = 0; d < s->domain_count; d++)
   {
      if (!s->domains[d].known)
         return false;
      for (part = 0; part < s->domain_parts[d]; part++)
      {
         rdvd_css_disc_entry_t *r = s->disc->ranges + s->domain_first[d] + part;
         memcpy(r->key, s->domains[d].key, 5);
         r->known = true;
      }
   }
   qsort(s->disc->ranges, s->disc->count, sizeof(s->disc->ranges[0]),
         rdvd_css_disc_compare_range);
   for (i = 1; i < s->disc->count; i++)
      if (s->disc->ranges[i].first_lba <= s->disc->ranges[i - 1].last_lba)
      {
         s->error = RDVD_CSS_DISC_METADATA;
         return false;
      }
   return true;
}
static bool rdvd_css_disc_enumerate(rdvd_css_disc_setup_t *s)
{
   unsigned set, sets;
   if (!rdvd_css_disc_metadata(s, 0))
      return false;
   sets = s->title_sets;
   if (sets > 99)
   {
      s->error = RDVD_CSS_DISC_METADATA;
      return false;
   }
   if (!rdvd_css_disc_domain(s, 0, false))
      return false;
   for (set = 1; set <= sets; set++)
      if (rdvd_css_disc_cancelled(s) || !rdvd_css_disc_metadata(s, set) ||
          !rdvd_css_disc_domain(s, set, false) ||
          !rdvd_css_disc_domain(s, set, true))
         return false;
   return true;
}
rdvd_css_disc_t *rdvd_css_disc_prepare(const char *path,
                                       rdvd_css_disc_cancel_t cancel,
                                       void *opaque,
                                       enum rdvd_css_disc_error *error)
{
   rdvd_css_disc_setup_t *s;
   rdvd_css_disc_t *result = NULL;
   char device[1024];
   uint8_t challenge[10];
   uint8_t copyright_cdb[12], copyright_data[8];
   size_t transferred;
   unsigned i;
   enum rdvd_css_disc_error failure = RDVD_CSS_DISC_INVALID;
   if (error)
      *error = failure;
   if (!path || strncmp(path, "cdrom://", 8) ||
       strcmp(path_get_extension(path), "iso") ||
       strlcpy(device, path, sizeof(device)) >= sizeof(device))
      return NULL;
   path_remove_extension(device);
   if (strlcat(device, ".device", sizeof(device)) >= sizeof(device))
      return NULL;
   s = (rdvd_css_disc_setup_t *)calloc(1, sizeof(*s));
   if (!s)
   {
      if (error)
         *error = RDVD_CSS_DISC_MEMORY;
      return NULL;
   }
   s->cancel = cancel;
   s->opaque = opaque;
   s->error = RDVD_CSS_DISC_IO;
   s->disc = (rdvd_css_disc_t *)calloc(1, sizeof(*s->disc));
   if (!s->disc)
   {
      s->error = RDVD_CSS_DISC_MEMORY;
      goto done;
   }
   if (rdvd_css_disc_cancelled(s))
      goto done;
   s->track = cdfs_open_data_track(path);
   s->control = retro_vfs_file_open_impl(device, RETRO_VFS_FILE_ACCESS_READ, 0);
   if (!s->track || !s->control)
      goto done;
   s->track->stream_sector_size = 2048;
   s->track->stream_sector_header_size = 0;
   memset(copyright_cdb, 0, sizeof(copyright_cdb));
   memset(copyright_data, 0, sizeof(copyright_data));
   copyright_cdb[0] = 0xad;
   copyright_cdb[7] = 1;
   copyright_cdb[9] = sizeof(copyright_data);
   transferred = 0;
   if (rdvd_css_disc_command(s, copyright_cdb, RDVD_CSS_READ, copyright_data,
                             sizeof(copyright_data), &transferred) &&
       copyright_data[0] == 0 && copyright_data[1] >= 6 &&
       copyright_data[4] == 0)
      s->clear_disc = true;
   s->css = rdvd_css_new(rdvd_css_disc_command, s);
   if (!s->clear_disc && s->css && rdvd_css_disc_entropy(challenge) &&
       rdvd_css_authenticate(s->css, challenge) &&
       rdvd_css_disc_key(s->css, NULL, 0))
      s->authenticated = true;
   memset(challenge, 0, sizeof(challenge));
   if (!rdvd_css_disc_enumerate(s))
      goto done;
   if (!rdvd_css_disc_resolve(s) || !rdvd_css_disc_publish(s))
      goto done;
   result = s->disc;
   s->disc = NULL;
   s->error = RDVD_CSS_DISC_OK;
done:
   failure = s->error;
   rdvd_css_free(s->css);
   rdvd_keycheck_free(s->checker);
   memalign_free(s->sector_cache);
   if (s->control)
      retro_vfs_file_close_impl(s->control);
   for (i = 0; i < 9; i++)
      cdfs_close_file(s->files + i);
   cdfs_close_file(&s->metadata);
   if (s->track)
      cdfs_close_track(s->track);
   rdvd_css_disc_free(s->disc);
   memset(s, 0, sizeof(*s));
   free(s);
   if (error)
      *error = failure;
   return result;
}
#else
rdvd_css_disc_t *rdvd_css_disc_prepare(const char *path,
                                       rdvd_css_disc_cancel_t cancel,
                                       void *opaque,
                                       enum rdvd_css_disc_error *error)
{
   (void)path;
   (void)cancel;
   (void)opaque;
   if (error)
      *error = RDVD_CSS_DISC_UNSUPPORTED;
   return NULL;
}
#endif
