/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/rdvd_keycheck.h>
#include <streams/cdfs_file.h>
static int64_t source_test_seek(cdfs_file_t *, int64_t, int);
static int64_t source_test_read(cdfs_file_t *, void *, uint64_t);
static enum rdvd_keycheck_result source_test_verify(rdvd_keycheck_t *,
      rdvd_keycheck_read_t, void *, const uint8_t[5], uint32_t, unsigned,
      rdvd_keycheck_cancel_t, void *);
#define rdvd_keycheck_verify source_test_verify
#define cdfs_seek source_test_seek
#define cdfs_read_file source_test_read
#include "../../../streams/rdvd_disc.c"
#undef rdvd_keycheck_verify
#undef cdfs_seek
#undef cdfs_read_file
static unsigned failures, mode = 1, calls, expected_count = 48;
static uint8_t test_sector[2048];
static int64_t source_test_seek(cdfs_file_t *file, int64_t offset, int whence)
{
   (void)file;
   (void)whence;
   return offset;
}
static int64_t source_test_read(cdfs_file_t *file, void *data, uint64_t bytes)
{
   (void)file;
   memset(data, 0, (size_t)bytes);
   return (int64_t)bytes;
}
static bool supplied_key(void *opaque, const char *name, uint32_t lba,
      bool absolute, uint8_t key[5])
{
   (void)opaque;
   (void)name;
   (void)lba;
   (void)absolute;
   memset(key, 9, 5);
   return true;
}
static void encrypted_sector(void)
{
   memset(test_sector, 0, sizeof(test_sector));
   test_sector[2] = test_sector[16] = 1;
   test_sector[3] = 0xba;
   test_sector[4] = 0x44;
   test_sector[17] = 0xe0;
   test_sector[18] = 7;
   test_sector[19] = 0xec;
   test_sector[20] = 0xb0;
}
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "line %u: %s\n", \
      (unsigned)__LINE__, #c); failures++; } } while (0)
static enum rdvd_keycheck_result source_test_verify(rdvd_keycheck_t *check,
      rdvd_keycheck_read_t read, void *opaque, const uint8_t key[5],
      uint32_t first, unsigned count, rdvd_keycheck_cancel_t cancel,
      void *cancel_opaque)
{
   (void)check;
   (void)read;
   (void)opaque;
   (void)cancel;
   (void)cancel_opaque;
   calls++;
   CHECK(first == 0 && count == expected_count);
   if (mode == 3)
      return RDVD_KEYCHECK_IO;
   if (mode == 4)
      return RDVD_KEYCHECK_CANCELLED;
   if (mode == 5)
      return RDVD_KEYCHECK_INVALID;
   return mode == 2 || key[0] == 1 ? RDVD_KEYCHECK_VALID : RDVD_KEYCHECK_INVALID;
}
#undef CHECK
#define failures source_fixture_failures
#define main source_fixture_main
#include "rdvd_disc_test.c"
#undef main
#undef failures
#undef CHECK
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "line %u: %s\n", \
      (unsigned)__LINE__, #c); failures++; } } while (0)
static void legacy_domain_test(void)
{
   static const char *names[] = {
      "VIDEO_TS.IFO", "VIDEO_TS.BUP", "VTS_01_0.IFO", "VTS_02_0.IFO",
      "VTS_01_1.VOB", "VTS_01_2.VOB", "VTS_02_1.VOB", "VTS_02_2.VOB",
      "VIDEO_TS.VOB", "VTS_01_0.VOB"
   };
   uint8_t *t;
   unsigned i;
   rdvd_disc_t *d;
   uint8_t key[5] = {1, 2, 3, 4, 5};
   /* Caller runs this case in a fresh temporary directory. Reuse the
    * public source fixture's real IFO/filesystem loader, with two VTSes. */
   fixtures();
   management(0);
   bytes[0x3f] = 2;
   t = bytes + 2048;
   t[1] = 2;
   t[7] = 31;
   t[9] = t[21] = 1;
   t[11] = t[23] = 2;
   t[14] = t[15] = t[27] = 1;
   t[26] = 2;
   write_file("VIDEO_TS.BUP", bytes, sizeof(bytes));
   write_file("VTS_02_1.VOB", payload, sizeof(payload));
   write_file("VTS_02_2.VOB", payload, 2048);
   d = rdvd_disc_open(".", 1, 1);
   CHECK(d != NULL);
   if (d)
   {
      CHECK(d->route_set == 1 && d->route_domain == RDVD_NAV_TITLE);
      rdvd_remember_key(d, key);
      mode = 1;
      expected_count = 1;
      encrypted_sector();
      CHECK(rdvd_movie_sector(d, d->files, 0, test_sector));
      CHECK(d->domain_key_valid[3]);
      CHECK(rdvd_disc_select(d, 2, 1));
      CHECK(d->route_set == 2 && d->route_domain == RDVD_NAV_TITLE);
      mode = 5;
      encrypted_sector();
      /* VTS2 must never inherit VTS1's cached key when legacy select()
       * changes titles, even though no explicit navigation route was used. */
      CHECK(!rdvd_movie_sector(d, d->files, 0, test_sector));
      CHECK(!d->domain_key_valid[5]);
      rdvd_disc_close(d);
   }
   CHECK(!source_fixture_failures);
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
      remove(names[i]);
}
int main(int argc, char **argv)
{
   rdvd_disc_t *d = (rdvd_disc_t *)calloc(1, sizeof(*d));
   rdvd_disc_file_t *f;
   uint8_t first[5] = {1, 2, 3, 4, 5}, other[5] = {8, 7, 6, 5, 4};
   CHECK(d != NULL);
   if (!d)
      return 1;
   d->carry = (uint8_t *)malloc(2048);
   CHECK(d->carry != NULL);
   if (!d->carry)
   {
      rdvd_disc_close(d);
      return 1;
   }
   f = d->files;
   d->map.segments = 1;
   f->size = d->sizes[0] = d->remaining = 48 * 2048;
   d->checker = (rdvd_keycheck_t *)1;
   CHECK(!rdvd_candidate_key(d, f, 0) && !calls);
   rdvd_remember_key(d, first);
   rdvd_remember_key(d, first);
   CHECK(d->key_count == 1);
   CHECK(rdvd_candidate_key(d, f, 0) && f->key_valid);
   CHECK(!memcmp(f->key, first, 5) && calls == 1);
   /* Domain/file closure must invalidate its local key but preserve only
    * independently authenticated/recovered candidates owned by the disc. */
   rdvd_file_close(f);
   CHECK(!f->key_valid && d->key_count == 1);
   f->size = d->sizes[0] = d->remaining = 8 * 2048;
   expected_count = 8;
   CHECK(rdvd_candidate_key(d, f, 0) && f->key_valid);
   f->key_valid = false;
   memset(f->key, 0, 5);
   mode = 5;
   CHECK(!rdvd_candidate_key(d, f, 0) && !f->key_valid && !f->key[0]);
   rdvd_remember_key(d, other);
   mode = 2;
   CHECK(!rdvd_candidate_key(d, f, 0) && !f->key_valid && !f->key[0]);
   mode = 3;
   CHECK(!rdvd_candidate_key(d, f, 0) && d->error == RDVD_DISC_ERROR_IO);
   d->error = RDVD_DISC_ERROR_NONE;
   mode = 4;
   CHECK(!rdvd_candidate_key(d, f, 0) && d->error == RDVD_DISC_ERROR_CANCELLED);
   d->error = RDVD_DISC_ERROR_NONE;
   d->route_set = 1;
   d->route_domain = RDVD_NAV_TITLE;
   memcpy(d->domain_keys[3], first, 5);
   d->domain_key_valid[3] = true;
   {
      unsigned old_calls = calls;
      f->key_valid = false;
      encrypted_sector();
      CHECK(rdvd_movie_sector(d, f, 0, test_sector));
      CHECK(calls == old_calls && !memcmp(f->key, first, 5));
      rdvd_file_close(f);
      f = d->files + 1;
      encrypted_sector();
      CHECK(rdvd_movie_sector(d, f, 0, test_sector));
      CHECK(calls == old_calls && !memcmp(f->key, first, 5));
      rdvd_disc_set_key_provider(d, supplied_key, NULL);
      encrypted_sector();
      CHECK(rdvd_movie_sector(d, f, 0, test_sector));
      CHECK(f->key[0] == 9 && d->domain_keys[3][0] == 1);
   }
   d->checker = NULL;
   rdvd_disc_close(d);
   if (argc > 1 && !strcmp(argv[1], "--fixtures"))
      legacy_domain_test();
   printf("DVD source candidate keys: %u failures\n", failures);
   return failures ? 1 : 0;
}
