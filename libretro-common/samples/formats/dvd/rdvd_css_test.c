/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>
#include <formats/rdvd_css.h>
#include "rdvd_css_vectors.h"

static unsigned rdvd_css_test_failures;
static uint8_t rdvd_css_test_sector[2048];
#define CSS_CHECK(c)                                                           \
   do                                                                          \
   {                                                                           \
      if (!(c))                                                                \
      {                                                                        \
         fprintf(stderr, "line %u: %s\n", (unsigned)__LINE__, #c);             \
         rdvd_css_test_failures++;                                             \
      }                                                                        \
   } while (0)

typedef struct css_mock
{
   unsigned step, fail_at, short_at, bad_at, releases;
   bool owns, alternate, corrupt_disc, clear_title;
} css_mock_t;

static bool css_command(void *opaque, const uint8_t cdb[12],
                        enum rdvd_css_direction direction, void *data,
                        size_t size, size_t *transferred)
{
   static const uint8_t first[5] = {0xad, 0x3b, 0x72, 0x1a, 0x2c};
   static const uint8_t second[5] = {0x70, 0xbc, 0x3e, 0xc1, 0x45};
   static const uint8_t bus[5] = {0x82, 0x19, 0x55, 0x95, 0xfe};
   static const uint8_t self[5] = {0x9b, 0x89, 0x69, 0x57, 0xc3};
   static const uint8_t disc[5] = {0x2f, 0x88, 0xfa, 0xc1, 0x0d};
   static const uint8_t title[5] = {0xca, 0xa4, 0xdc, 0xff, 0x40};
   static const uint8_t alternate[5] = {0xff, 0x98, 0x53, 0xeb, 0xd5};
   css_mock_t *mock = (css_mock_t *)opaque;
   uint8_t *bytes = (uint8_t *)data;
   unsigned i, step;
   *transferred = 0;
   if (cdb[0] == 0xa4 && (cdb[10] & 63) == 63)
   {
      CSS_CHECK(direction == RDVD_CSS_NONE && !size && !data);
      CSS_CHECK(mock->owns && cdb[10] == 0xbf);
      mock->releases++;
      mock->owns = false;
      return true;
   }
   step = ++mock->step;
   CSS_CHECK(cdb[10] == (step == 1
                             ? 0
                             : (unsigned)(0x80 | (step == 2 || step == 4 ? 1
                                                  : step == 3            ? 2
                                                  : step == 5            ? 3
                                                  : step == 7            ? 4
                                                              : 0))));
   CSS_CHECK(cdb[8] == (size >> 8) && cdb[9] == (size & 255));
   if (mock->fail_at == step)
      return false;
   *transferred = mock->short_at == step ? size - 1 : size;
   if (direction == RDVD_CSS_READ)
      memset(data, 0, size);
   switch (step)
   {
   case 1:
      CSS_CHECK(cdb[0] == 0xa4 && size == 8 && direction == RDVD_CSS_READ);
      bytes[1] = 6;
      bytes[7] = 0x80;
      mock->owns = true;
      break;
   case 2:
      CSS_CHECK(cdb[0] == 0xa3 && size == 16 && direction == RDVD_CSS_WRITE);
      CSS_CHECK(bytes[1] == 14);
      for (i = 0; i < 10; i++)
         CSS_CHECK(bytes[4 + i] == 9 - i);
      break;
   case 3:
      CSS_CHECK(cdb[0] == 0xa4 && size == 12 && direction == RDVD_CSS_READ);
      bytes[1] = 10;
      for (i = 0; i < 5; i++)
         bytes[8 - i] = first[i];
      break;
   case 4:
      CSS_CHECK(cdb[0] == 0xa4 && size == 16 && direction == RDVD_CSS_READ);
      bytes[1] = 14;
      for (i = 0; i < 10; i++)
         bytes[13 - i] = (uint8_t)(10 + i);
      break;
   case 5:
      CSS_CHECK(cdb[0] == 0xa3 && size == 12 && direction == RDVD_CSS_WRITE);
      CSS_CHECK(bytes[1] == 10);
      for (i = 0; i < 5; i++)
         CSS_CHECK(bytes[8 - i] == second[i]);
      break;
   case 6:
      CSS_CHECK(cdb[0] == 0xad && cdb[7] == 2 && size == 2052 &&
                direction == RDVD_CSS_READ);
      bytes[0] = 8;
      bytes[1] = 2;
      memcpy(bytes + 4, self, 5);
      if (!mock->corrupt_disc)
         memcpy(bytes + 4 + 7 * 5, mock->alternate ? alternate : disc, 5);
      for (i = 0; i < 2048; i++)
         bytes[4 + i] ^= bus[4 - i % 5];
      break;
   case 7:
      CSS_CHECK(cdb[0] == 0xa4 && size == 12 && direction == RDVD_CSS_READ);
      CSS_CHECK(cdb[2] == 0x12 && cdb[3] == 0x34 && cdb[4] == 0x56 &&
                cdb[5] == 0x78);
      bytes[1] = 10;
      for (i = 0; i < 5; i++)
         bytes[5 + i] = (mock->clear_title ? 0 : title[i]) ^ bus[4 - i];
      break;
   default:
      CSS_CHECK(false);
      return false;
   }
   if (mock->bad_at == step && direction == RDVD_CSS_READ)
      bytes[1] = 0xff;
   return true;
}

static void css_vectors(void)
{
   uint8_t challenge[10], key[5], clear[5],
       encrypted[5] = {0x83, 0x27, 0xd1, 0x69, 0xb4};
   static const uint8_t expected[2][5] = {{0xee, 0xcc, 0xc1, 0x58, 0xe9},
                                          {0x42, 0x22, 0x26, 0x77, 0xc3}};
   unsigned i, kind, variant;
   uint32_t hash = 2166136261u;
   for (i = 0; i < 10; i++)
      challenge[i] = (uint8_t)i;
   for (kind = 0; kind < 3; kind++)
      for (variant = 0; variant < 32; variant++)
      {
         CSS_CHECK(rdvd_css_auth_key(kind, variant, challenge, key));
         CSS_CHECK(!memcmp(key, rdvd_css_auth_vectors[kind * 32 + variant], 5));
      }
   CSS_CHECK(rdvd_css_auth_key(0, 0, challenge, challenge));
   CSS_CHECK(!memcmp(challenge, rdvd_css_auth_vectors[0], 5));
   for (i = 0; i < 10; i++)
      challenge[i] = (uint8_t)i;
   CSS_CHECK(!rdvd_css_auth_key(3, 0, challenge, key));
   CSS_CHECK(!rdvd_css_auth_key(0, 32, challenge, key));
   for (i = 0; i < 5; i++)
      key[i] = (uint8_t)(i * 37 + 9);
   for (kind = 0; kind < 2; kind++)
   {
      CSS_CHECK(rdvd_css_decrypt_key(kind != 0, key, encrypted, clear));
      CSS_CHECK(!memcmp(clear, expected[kind], 5));
      memcpy(clear, encrypted, sizeof(clear));
      CSS_CHECK(rdvd_css_decrypt_key(kind != 0, key, clear, clear));
      CSS_CHECK(!memcmp(clear, expected[kind], 5));
   }
   for (i = 0; i < 2048; i++)
      rdvd_css_test_sector[i] = (uint8_t)(i * 29 + 17);
   rdvd_css_test_sector[20] |= 48;
   CSS_CHECK(!rdvd_css_unscramble(rdvd_css_test_sector, NULL));
   CSS_CHECK(rdvd_css_unscramble(rdvd_css_test_sector, key));
   CSS_CHECK(!(rdvd_css_test_sector[20] & 48));
   for (i = 0; i < 2048; i++)
      hash = (hash ^ rdvd_css_test_sector[i]) * 16777619u;
   CSS_CHECK(hash == 0x33275079u);
   CSS_CHECK(rdvd_css_unscramble(rdvd_css_test_sector, NULL));
   CSS_CHECK(!rdvd_css_unscramble(NULL, key));
}

static void css_sessions(void)
{
   static const uint8_t expected[5] = {0x26, 0xd4, 0x8b, 0x61, 0xaf};
   uint8_t challenge[10], key[5];
   css_mock_t mock;
   rdvd_css_t *css;
   unsigned i, failure;
   for (i = 0; i < 10; i++)
      challenge[i] = (uint8_t)i;
   for (failure = 0; failure <= 7; failure++)
   {
      memset(&mock, 0, sizeof(mock));
      mock.fail_at = failure;
      css = rdvd_css_new(css_command, &mock);
      CSS_CHECK(css != NULL);
      if (!css)
         continue;
      if (!failure || failure > 5)
      {
         CSS_CHECK(rdvd_css_authenticate(css, challenge));
         CSS_CHECK(rdvd_css_disc_key(css, NULL, 0) == (failure != 6));
         if (failure != 6)
         {
            CSS_CHECK(rdvd_css_title_key(css, 0x12345678u, key) ==
                      (failure != 7));
            if (!failure)
               CSS_CHECK(!memcmp(key, expected, 5));
         }
      }
      else
         CSS_CHECK(!rdvd_css_authenticate(css, challenge));
      rdvd_css_free(css);
      CSS_CHECK(mock.releases == (failure == 1 ? 0u : 1u));
      CSS_CHECK(!mock.owns);
   }
   for (failure = 2; failure <= 4; failure++)
   {
      memset(&mock, 0, sizeof(mock));
      mock.short_at = failure;
      css = rdvd_css_new(css_command, &mock);
      CSS_CHECK(!rdvd_css_authenticate(css, challenge));
      rdvd_css_free(css);
      CSS_CHECK(mock.releases == 1 && !mock.owns);
      memset(&mock, 0, sizeof(mock));
      mock.bad_at = failure;
      if (failure == 2)
         continue;
      css = rdvd_css_new(css_command, &mock);
      CSS_CHECK(!rdvd_css_authenticate(css, challenge));
      rdvd_css_free(css);
      CSS_CHECK(mock.releases == 1 && !mock.owns);
   }
   for (failure = 0; failure < 6; failure++)
   {
      memset(&mock, 0, sizeof(mock));
      if (failure == 0)
         mock.alternate = true;
      if (failure == 1)
         mock.corrupt_disc = true;
      if (failure == 2)
         mock.short_at = 6;
      if (failure == 3)
         mock.bad_at = 6;
      if (failure == 4)
         mock.short_at = 7;
      if (failure == 5)
         mock.clear_title = true;
      css = rdvd_css_new(css_command, &mock);
      CSS_CHECK(rdvd_css_authenticate(css, challenge));
      if (failure >= 1 && failure <= 3)
         CSS_CHECK(!rdvd_css_disc_key(css, NULL, 0));
      else
      {
         CSS_CHECK(rdvd_css_disc_key(css, NULL, 0));
         memset(key, 0xab, sizeof(key));
         CSS_CHECK(rdvd_css_title_key(css, 0x12345678u, key) == (failure != 4));
         if (!failure)
            CSS_CHECK(!memcmp(key, expected, 5));
         if (failure >= 4)
            CSS_CHECK(!key[0] && !key[1] && !key[2] && !key[3] && !key[4]);
      }
      rdvd_css_free(css);
      CSS_CHECK(mock.releases == 1 && !mock.owns);
   }
   CSS_CHECK(!rdvd_css_new(NULL, NULL));
   memset(&mock, 0, sizeof(mock));
   mock.bad_at = 1;
   css = rdvd_css_new(css_command, &mock);
   CSS_CHECK(!rdvd_css_authenticate(css, challenge));
   rdvd_css_free(css);
   CSS_CHECK(mock.releases == 1 && !mock.owns);
   memset(&mock, 0, sizeof(mock));
   css = rdvd_css_new(css_command, &mock);
   CSS_CHECK(!rdvd_css_disc_key(css, NULL, 0));
   CSS_CHECK(!rdvd_css_title_key(css, 0, key));
   CSS_CHECK(!mock.step);
   CSS_CHECK(rdvd_css_authenticate(css, challenge));
   mock.step = 0;
   CSS_CHECK(rdvd_css_authenticate(css, challenge));
   rdvd_css_free(css);
   CSS_CHECK(mock.releases == 2 && !mock.owns);
   rdvd_css_free(NULL);
}

static void css_maps(void)
{
   rdvd_css_key_range_t ranges[2];
   uint8_t key[5];
   memset(ranges, 0, sizeof(ranges));
   ranges[0].first_lba = 8;
   ranges[0].last_lba = 16;
   ranges[0].key[0] = 42;
   ranges[1].first_lba = 17;
   ranges[1].last_lba = 32;
   ranges[1].key[0] = 43;
   CSS_CHECK(rdvd_css_key_lookup(ranges, 2, 16, key) && key[0] == 42);
   CSS_CHECK(rdvd_css_key_lookup(ranges, 2, 17, key) && key[0] == 43);
   CSS_CHECK(!rdvd_css_key_lookup(ranges, 2, 33, key) && !key[0]);
   ranges[1].first_lba = 16;
   CSS_CHECK(!rdvd_css_key_lookup(ranges, 2, 16, key) && !key[0]);
   CSS_CHECK(!rdvd_css_key_lookup(NULL, 0, 16, key));
}

static void css_candidate_checks(const uint8_t expected[5])
{
   static uint8_t original[2048];
   uint8_t wrong[5];
   unsigned j;
   memcpy(original, rdvd_css_test_sector, sizeof(original));
   CSS_CHECK(rdvd_css_check_sector_key(rdvd_css_test_sector, expected));
   CSS_CHECK(!memcmp(original, rdvd_css_test_sector, sizeof(original)));
   for (j = 0; j < 5; j++)
   {
      memcpy(wrong, expected, 5);
      wrong[j] ^= 1;
      CSS_CHECK(!rdvd_css_check_sector_key(rdvd_css_test_sector, wrong));
   }
   CSS_CHECK(!memcmp(original, rdvd_css_test_sector, sizeof(original)));
}

static void css_recovery(void)
{
   static const uint8_t salt[5] = {0x47, 0x21, 0x69, 0xb3, 8};
   static const size_t offsets[3] = {128, 512, 2016};
   static const uint8_t short_padding[16] = {0x21, 0xd8, 0xda, 0x47, 0x6a, 0xf0,
                                             0xfd, 0x53, 0x3d, 0x5f, 0x67, 0xb4,
                                             0x67, 0x82, 0x4c, 0x9d};
   static const uint8_t short_repeat[16] = {0x58, 0x61, 0xcb, 0x34, 0xd9, 0x38,
                                            0x79, 0xc9, 0xc4, 0x19, 0x34, 0x7c,
                                            0x4c, 0xc2, 0x36, 0x32};
   static const uint8_t repeat_pattern[6] = {0xa3, 0x17, 0xc9,
                                             0x5e, 0x82, 0x6b};
   uint8_t plaintext[32], key[5], expected[5] = {0};
   unsigned i, vector;
   CSS_CHECK(!rdvd_css_check_sector_key(NULL, expected));
   CSS_CHECK(!rdvd_css_check_sector_key(rdvd_css_test_sector, NULL));
   memset(plaintext, 255, sizeof(plaintext));
   for (i = 0; i < 5; i++)
      expected[i] = (uint8_t)(i * 37 + 9);
   for (vector = 0; vector < 3; vector++)
   {
      memset(rdvd_css_test_sector, 0, sizeof(rdvd_css_test_sector));
      rdvd_css_test_sector[20] = 48;
      memcpy(rdvd_css_test_sector + 84, salt, 5);
      memcpy(rdvd_css_test_sector + offsets[vector],
             rdvd_css_recovery_vectors[vector], 32);
      CSS_CHECK(rdvd_css_recover_title_key(
          rdvd_css_test_sector, offsets[vector], plaintext, 32, key));
      CSS_CHECK(!memcmp(key, expected, 5));
      if (vector == 0)
      {
         memset(rdvd_css_test_sector + 96, 255, 32);
         CSS_CHECK(rdvd_css_recover_sector_key(rdvd_css_test_sector, key));
         css_candidate_checks(expected);
         CSS_CHECK(!memcmp(key, expected, 5));
      }
      rdvd_css_test_sector[offsets[vector] + 17] ^= 1;
      CSS_CHECK(!rdvd_css_recover_title_key(
          rdvd_css_test_sector, offsets[vector], plaintext, 32, key));
      CSS_CHECK(!key[0] && !key[1] && !key[2] && !key[3] && !key[4]);
   }
   CSS_CHECK(!rdvd_css_recover_title_key(rdvd_css_test_sector, 128, plaintext,
                                         15, key));
   CSS_CHECK(!rdvd_css_recover_title_key(rdvd_css_test_sector, 127, plaintext,
                                         32, key));
   CSS_CHECK(!rdvd_css_recover_title_key(rdvd_css_test_sector, 2040, plaintext,
                                         32, key));
   memset(rdvd_css_test_sector, 0, sizeof(rdvd_css_test_sector));
   rdvd_css_test_sector[20] = 48;
   for (i = 32; i < 128; i++)
      rdvd_css_test_sector[i] = (uint8_t)((i - 32) % 24);
   memcpy(rdvd_css_test_sector + 128, rdvd_css_periodic_vector, 32);
   CSS_CHECK(rdvd_css_recover_sector_key(rdvd_css_test_sector, key));
   css_candidate_checks(expected);
   CSS_CHECK(!memcmp(key, expected, 5));
   memset(rdvd_css_test_sector, 0, sizeof(rdvd_css_test_sector));
   rdvd_css_test_sector[20] = 48;
   for (i = 32; i < 128; i++)
      rdvd_css_test_sector[i] = (uint8_t)(i * 77 + 13);
   memcpy(rdvd_css_test_sector + 84, salt, 5);
   memcpy(rdvd_css_test_sector + 2016, rdvd_css_recovery_vectors[2], 32);
   CSS_CHECK(rdvd_css_recover_sector_key(rdvd_css_test_sector, key));
   css_candidate_checks(expected);
   CSS_CHECK(!memcmp(key, expected, 5));
   /* A visible clear-prefix repetition is a hypothesis, not proof that
    * the payload continues it. Valid trailing padding must still be tried. */
   memset(rdvd_css_test_sector + 96, 0, 32);
   CSS_CHECK(rdvd_css_recover_sector_key(rdvd_css_test_sector, key));
   css_candidate_checks(expected);
   CSS_CHECK(!memcmp(key, expected, 5));
   rdvd_css_test_sector[2040] ^= 1;
   CSS_CHECK(!rdvd_css_recover_sector_key(rdvd_css_test_sector, key));
   CSS_CHECK(!rdvd_css_check_sector_key(rdvd_css_test_sector, expected));
   CSS_CHECK(!key[0] && !key[1] && !key[2] && !key[3] && !key[4]);
   memset(rdvd_css_test_sector, 0, sizeof(rdvd_css_test_sector));
   rdvd_css_test_sector[2] = 1;
   rdvd_css_test_sector[3] = 0xba;
   rdvd_css_test_sector[4] = 0x44;
   rdvd_css_test_sector[13] = 0xf8;
   rdvd_css_test_sector[16] = 1;
   rdvd_css_test_sector[17] = 0xe0;
   rdvd_css_test_sector[18] = 7;
   rdvd_css_test_sector[19] = 0xdc;
   rdvd_css_test_sector[20] = 0xa0;
   memcpy(rdvd_css_test_sector + 84, salt, 5);
   memcpy(rdvd_css_test_sector + 2032, short_padding, sizeof(short_padding));
   CSS_CHECK(rdvd_css_recover_sector_key(rdvd_css_test_sector, key));
   css_candidate_checks(expected);
   CSS_CHECK(!memcmp(key, expected, 5));
   rdvd_css_test_sector[2040] ^= 1;
   CSS_CHECK(!rdvd_css_recover_sector_key(rdvd_css_test_sector, key));
   CSS_CHECK(!rdvd_css_check_sector_key(rdvd_css_test_sector, expected));
   CSS_CHECK(!key[0] && !key[1] && !key[2] && !key[3] && !key[4]);
   memset(rdvd_css_test_sector, 0, sizeof(rdvd_css_test_sector));
   rdvd_css_test_sector[20] = 48;
   for (i = 32; i < 116; i++)
      rdvd_css_test_sector[i] = (uint8_t)(i * 77 + 13);
   memcpy(rdvd_css_test_sector + 84, salt, 5);
   for (i = 116; i < 128; i++)
      rdvd_css_test_sector[i] = repeat_pattern[(i - 116) % 6];
   memcpy(rdvd_css_test_sector + 128, short_repeat, sizeof(short_repeat));
   CSS_CHECK(rdvd_css_recover_sector_key(rdvd_css_test_sector, key));
   css_candidate_checks(expected);
   CSS_CHECK(!memcmp(key, expected, 5));
   rdvd_css_test_sector[138] ^= 1;
   CSS_CHECK(!rdvd_css_recover_sector_key(rdvd_css_test_sector, key));
   CSS_CHECK(!rdvd_css_check_sector_key(rdvd_css_test_sector, expected));
}

static void css_classification(void)
{
   uint8_t *sector = rdvd_css_test_sector;
   memset(sector, 0, 2048);
   sector[2] = 1;
   sector[3] = 0xba;
   sector[4] = 0x44;
   sector[13] = 0xf8;
   sector[16] = 1;
   sector[17] = 0xe0;
   sector[18] = 7;
   sector[19] = 0xec;
   sector[20] = 0xa0;
   CSS_CHECK(rdvd_css_sector_encrypted(sector));
   sector[20] = 0x80;
   CSS_CHECK(!rdvd_css_sector_encrypted(sector));
   sector[20] = 0xa0;
   sector[17] = 0xbb;
   CSS_CHECK(!rdvd_css_sector_encrypted(sector));
   sector[17] = 0xbf;
   CSS_CHECK(!rdvd_css_sector_encrypted(sector));
   sector[17] = 0xbe;
   CSS_CHECK(!rdvd_css_sector_encrypted(sector));
   sector[17] = 0xbd;
   CSS_CHECK(rdvd_css_sector_encrypted(sector));
   sector[17] = 0xc0;
   CSS_CHECK(rdvd_css_sector_encrypted(sector));
   sector[17] = 0xef;
   CSS_CHECK(rdvd_css_sector_encrypted(sector));
   sector[13] = 0xf9;
   CSS_CHECK(!rdvd_css_sector_encrypted(sector));
   sector[13] = 0xf8;
   sector[18] = 0;
   sector[19] = 2;
   CSS_CHECK(!rdvd_css_sector_encrypted(sector));
   sector[19] = 3;
   sector[22] = 1;
   CSS_CHECK(!rdvd_css_sector_encrypted(sector));
   sector[22] = 0;
   CSS_CHECK(rdvd_css_sector_encrypted(sector));
   CSS_CHECK(!rdvd_css_sector_encrypted(NULL));
}

int main(void)
{
   css_vectors();
   css_sessions();
   css_maps();
   css_recovery();
   css_classification();
   printf("DVD CSS: %u failures\n", rdvd_css_test_failures);
   return rdvd_css_test_failures ? 1 : 0;
}
