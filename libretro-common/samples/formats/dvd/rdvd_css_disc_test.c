/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/rdvd_keycheck.h>
#ifdef HAVE_CDROM
#include <streams/cdfs_file.h>
#include <cdrom/cdrom.h>
#include <formats/rdvd_css.h>
static int64_t css_test_size(cdfs_file_t *);
static int css_test_blocks(libretro_vfs_implementation_file *, uint32_t, uint32_t, void *);
static bool css_test_recover(const uint8_t[2048], uint8_t[5]);
static enum rdvd_keycheck_result css_test_verify(rdvd_keycheck_t *,
      rdvd_keycheck_read_t, void *, const uint8_t[5], uint32_t, unsigned,
      rdvd_keycheck_cancel_t, void *);
#define rdvd_keycheck_verify css_test_verify
#define cdfs_get_size css_test_size
#define cdrom_read_blocks css_test_blocks
#define rdvd_css_recover_sector_key css_test_recover
#endif
/* White-box checks the bounded immutable map without exposing key material
 * through a public diagnostic API. Compile this file, not a second copy of
 * rdvd_css_disc.c. The optional argument exercises real physical setup. */
#include "../../../streams/rdvd_css_disc.c"
#undef rdvd_keycheck_verify
#undef cdfs_get_size
#undef cdrom_read_blocks
#undef rdvd_css_recover_sector_key
static unsigned failures;
#define CHECK(c)                                                               \
   do                                                                          \
   {                                                                           \
      if (!(c))                                                                \
      {                                                                        \
         fprintf(stderr, "line %u: %s\n", (unsigned)__LINE__, #c);             \
         failures++;                                                           \
      }                                                                        \
   } while (0)
static uint8_t input[4096], saved[4096], expected[4096];
static void scrambled(uint8_t *p, unsigned seed)
{
   unsigned i;
   for (i = 0; i < 2048; i++)
      p[i] = (uint8_t)(i * 13 + seed);
   p[0] = p[1] = 0;
   p[2] = 1;
   p[3] = 0xba;
   p[4] = 0x44;
   p[13] = 0;
   p[14] = p[15] = 0;
   p[16] = 1;
   p[17] = 0xe0;
   p[18] = 7;
   p[19] = 0xec;
   p[20] = 0xb0;
   p[22] = 0;
}
#ifdef HAVE_CDROM
static cdfs_file_t *zero_size_file;
static int64_t css_test_size(cdfs_file_t *file)
{
   return file == zero_size_file ? 0 : cdfs_get_size(file);
}
static unsigned verification_mode, verification_calls;
static int css_test_blocks(libretro_vfs_implementation_file *file,
      uint32_t first, uint32_t count, void *data)
{
   unsigned i;
   if (!verification_mode)
      return cdrom_read_blocks(file, first, count, data);
   memset(data, 0, (size_t)count * 2048);
   if (verification_mode == 6)
      for (i = 0; i < count; i++)
      {
         uint8_t *p = (uint8_t *)data + (size_t)i * 2048;
         p[2] = p[16] = 1;
         p[3] = 0xba;
         p[4] = 0x44;
         p[17] = 0xe0;
         p[18] = 7;
         p[19] = 0xec;
         p[20] = 0xb0;
         p[80] = (uint8_t)(first + i);
      }
   return 0;
}
static bool css_test_recover(const uint8_t sector[2048], uint8_t key[5])
{
   if (verification_mode == 6)
   {
      if (sector[80] != 100)
         return false;
      memset(key, 9, 5);
      return true;
   }
   return rdvd_css_recover_sector_key(sector, key);
}
static enum rdvd_keycheck_result css_test_verify(rdvd_keycheck_t *check,
      rdvd_keycheck_read_t read, void *opaque, const uint8_t key[5],
      uint32_t first, unsigned count, rdvd_keycheck_cancel_t cancel,
      void *cancel_opaque)
{
   if (!verification_mode)
      return rdvd_keycheck_verify(check, read, opaque, key, first, count,
            cancel, cancel_opaque);
   verification_calls++;
   CHECK((first == 0 && count == 48)
         || (verification_mode == 6 && first == 0 && count == 11));
   if (verification_mode == 6)
      return ((rdvd_css_disc_setup_t *)opaque)->active_domain == 0 && key[0] == 9
            ? RDVD_KEYCHECK_VALID : RDVD_KEYCHECK_INVALID;
   if (verification_mode == 3)
      return RDVD_KEYCHECK_IO;
   if (verification_mode == 4)
      return RDVD_KEYCHECK_CANCELLED;
   return verification_mode == 2 || key[0] == 1
         ? RDVD_KEYCHECK_VALID : RDVD_KEYCHECK_INVALID;
}
static void two_pass_test(void)
{
   rdvd_css_disc_setup_t *s = (rdvd_css_disc_setup_t *)calloc(1, sizeof(*s));
   uint8_t first_key[5] = {1, 2, 3, 4, 5};
   uint8_t second_key[5] = {9, 8, 7, 6, 5};
   CHECK(s != NULL);
   if (!s)
      return;
   s->disc = (rdvd_css_disc_t *)calloc(1, sizeof(*s->disc));
   CHECK(s->disc != NULL);
   if (!s->disc)
   {
      free(s);
      return;
   }
   s->disc->count = 2;
   s->disc->ranges[0].first_lba = 10;
   s->disc->ranges[0].last_lba = 57;

   s->disc->ranges[1].first_lba = 100;
   s->disc->ranges[1].last_lba = 110;
   s->domain_count = 2;
   s->domain_first[0] = 0;
   s->domain_first[1] = 1;
   s->domain_parts[0] = s->domain_parts[1] = 1;
   s->domains[0].last_lba = 47;
   s->domains[0].full_recovery = true;
   s->domains[1].last_lba = 10;
   s->domains[1].known = s->domains[1].independent = true;
   memcpy(s->domains[1].key, first_key, 5);
   /* The first menu was unresolved before a later title supplied its
    * independently recovered key. Only the strict verifier may admit it. */
   CHECK(rdvd_css_disc_remember(s, first_key));
   CHECK(rdvd_css_disc_remember(s, first_key) && s->key_count == 1);
   s->checker = (rdvd_keycheck_t *)1;
   verification_mode = 1;
   verification_calls = 0;
   CHECK(rdvd_css_disc_resolve(s));
   CHECK(verification_calls == 1 && s->domains[0].known);
   CHECK(!memcmp(s->domains[0].key, first_key, 5));
   s->domains[0].known = false;
   memset(s->domains[0].key, 0, 5);
   CHECK(rdvd_css_disc_remember(s, second_key));
   verification_mode = 2;
   verification_calls = 0;
   CHECK(!rdvd_css_disc_resolve(s));
   CHECK(s->error == RDVD_CSS_DISC_KEY && verification_calls == 2);
   CHECK(!s->domains[0].known && !s->domains[0].key[0]);
   verification_mode = 3;
   s->domains[0].checked_keys = 0;
   CHECK(!rdvd_css_disc_resolve(s) && s->error == RDVD_CSS_DISC_IO);
   verification_mode = 4;
   s->domains[0].checked_keys = 0;
   CHECK(!rdvd_css_disc_resolve(s) && s->error == RDVD_CSS_DISC_CANCELLED);
   /* Earlier exhausted unknowns must be revisited after a later range
    * independently supplies a genuinely new key in the full-recovery pass. */
   verification_mode = 6;
   s->key_count = 1;
   s->domains[0].checked_keys = 0;
   s->domains[1].known = s->domains[1].independent = false;
   s->domains[1].checked_keys = 0;
   s->error = RDVD_CSS_DISC_OK;
   CHECK(rdvd_css_disc_resolve(s));
   CHECK(s->key_count == 2 && s->domains[0].known);
   CHECK(s->domains[0].key[0] == 9 && s->domains[1].independent);
   CHECK(!s->disc->ranges[0].known);
   CHECK(rdvd_css_disc_publish(s));
   CHECK(s->disc->ranges[0].known && s->disc->ranges[0].key[0] == 9);
   verification_mode = 0;
   s->checker = NULL;
   memalign_free(s->sector_cache);
   rdvd_css_disc_free(s->disc);
   free(s);
}
static bool cancel_now(void *opaque)
{
   (void)opaque;
   return true;
}
static bool cancel_file(void *opaque)
{
   FILE *file = fopen((const char *)opaque, "rb");
   if (!file)
      return false;
   fclose(file);
   return true;
}
static void image_test(const char *path)
{
   unsigned i;
   rdvd_css_disc_setup_t *s = (rdvd_css_disc_setup_t *)calloc(1, sizeof(*s));
   CHECK(s != NULL);
   if (!s)
      return;
   s->disc = (rdvd_css_disc_t *)calloc(1, sizeof(*s->disc));
   s->track = cdfs_open_data_track(path);
   CHECK(s->disc && s->track);
   if (s->disc && s->track)
   {
      s->track->stream_sector_size = 2048;
      s->track->stream_sector_header_size = 0;
      s->clear_disc = true;
      CHECK(rdvd_css_disc_enumerate(s));
      CHECK(rdvd_css_disc_resolve(s));
      CHECK(rdvd_css_disc_publish(s));
      CHECK(s->disc->count >= 3);
      for (i = 1; i < s->disc->count; i++)
         CHECK(s->disc->ranges[i].first_lba > s->disc->ranges[i - 1].last_lba);
      printf("Authored clear DVD preflight: %lu ranges\n",
             (unsigned long)s->disc->count);
      {
         uint64_t menu_cells;
         CHECK(rdvd_css_disc_metadata(s, 1));
         menu_cells = s->cell_start[0];
         CHECK(menu_cells != 0);
         zero_size_file = s->files;
         s->cell_start[0] = 0;
         CHECK(rdvd_css_disc_domain(s, 1, false));
         CHECK(!s->file_count);
         s->cell_start[0] = menu_cells;
         CHECK(!rdvd_css_disc_domain(s, 1, false));
         CHECK(s->error == RDVD_CSS_DISC_METADATA);
         zero_size_file = NULL;
      }
      {
         unsigned domains = s->domain_count;
         s->domain_count = RDVD_CSS_DISC_DOMAINS;
         CHECK(!rdvd_css_disc_domain(s, 1, false));
         CHECK(s->error == RDVD_CSS_DISC_LIMIT);
         s->domain_count = domains;
      }
      s->cancel = cancel_now;
      CHECK(!rdvd_css_disc_check_read(s, 0, input));
      CHECK(s->error == RDVD_CSS_DISC_CANCELLED);
   }
   for (i = 0; i < 9; i++)
      cdfs_close_file(s->files + i);
   cdfs_close_file(&s->metadata);
   if (s->track)
      cdfs_close_track(s->track);
   rdvd_css_disc_free(s->disc);
   free(s);
}
#endif
int main(int argc, char **argv)
{
   rdvd_css_disc_t *d = (rdvd_css_disc_t *)calloc(1, sizeof(*d));
   enum rdvd_css_disc_error error;
   unsigned i;
   if (!d)
      return 1;
   d->count = 2;
   d->ranges[0].first_lba = 10;
   d->ranges[0].last_lba = 10;
   d->ranges[1].first_lba = 11;
   d->ranges[1].last_lba = 14;
   d->ranges[0].known = d->ranges[1].known = true;
   for (i = 0; i < 5; i++)
   {
      d->ranges[0].key[i] = (uint8_t)(i + 1);
      d->ranges[1].key[i] = (uint8_t)(9 - i);
   }
   scrambled(input, 3);
   scrambled(input + 2048, 8);
   memcpy(expected, input, sizeof(input));
   CHECK(rdvd_css_unscramble(expected, d->ranges[0].key));
   CHECK(rdvd_css_unscramble(expected + 2048, d->ranges[1].key));
   CHECK(rdvd_css_disc_transform(d, 10, input, sizeof(input)));
   CHECK(!memcmp(input, expected, sizeof(input)));
   scrambled(input, 4);
   scrambled(input + 2048, 9);
   memcpy(saved, input, sizeof(input));
   CHECK(!rdvd_css_disc_transform(d, 14, input, sizeof(input)));
   CHECK(!memcmp(input, saved, sizeof(input)));
   CHECK(!rdvd_css_disc_transform(d, 10, input, 2047));
   CHECK(!rdvd_css_disc_transform(d, 0xffffffffu, input, sizeof(input)));
   CHECK(!rdvd_css_disc_transform(NULL, 10, input, sizeof(input)));
   CHECK(!rdvd_css_disc_transform(d, 10, NULL, 2048));
   CHECK(rdvd_css_disc_transform(d, 0, NULL, 0));
   memset(d->ranges[1].key, 0, 5);
   CHECK(!rdvd_css_disc_transform(d, 10, input, sizeof(input)));
   CHECK(!memcmp(input, saved, sizeof(input)));
   memset(input, 0, sizeof(input));
   CHECK(rdvd_css_disc_transform(d, 123, input, sizeof(input)));
   CHECK(!rdvd_css_disc_range(d, 9));
   CHECK(rdvd_css_disc_range(d, 10) == d->ranges);
   CHECK(rdvd_css_disc_range(d, 14) == d->ranges + 1);
   CHECK(!rdvd_css_disc_range(d, 15));
   rdvd_css_disc_free(d);
#ifdef HAVE_CDROM
   two_pass_test();
   CHECK(!rdvd_css_disc_prepare("ordinary.iso", NULL, NULL, &error));
   CHECK(error == RDVD_CSS_DISC_INVALID);
   CHECK(!rdvd_css_disc_prepare("cdrom://Z:/drive.iso", cancel_now, NULL,
                                &error));
   CHECK(error == RDVD_CSS_DISC_CANCELLED);
#endif
   if (argc > 1)
   {
#ifdef HAVE_CDROM
      if (strcmp(argv[1], "--image") == 0 && argc > 2)
         image_test(argv[2]);
      else
#endif
      {
         rdvd_css_disc_cancel_t cancel = NULL;
         void *cancel_opaque = NULL;
#ifdef HAVE_CDROM
         if (argc > 2)
         {
            cancel = cancel_file;
            cancel_opaque = argv[2];
         }
#endif
         d = rdvd_css_disc_prepare(argv[1], cancel, cancel_opaque, &error);
         printf("Physical DVD preflight: %s, error %u, ranges %lu\n",
                d ? "passed" : "failed", (unsigned)error,
                d ? (unsigned long)d->count : 0);
         CHECK(d != NULL);
         rdvd_css_disc_free(d);
      }
   }
   printf("DVD CSS disc: %u failures\n", failures);
   return failures ? 1 : 0;
}
