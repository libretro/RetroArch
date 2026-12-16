/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/rdvd_keycheck.h>
#include <formats/rdvd_css.h>
#include <formats/rmpeg1_ps.h>
#include <formats/rmpeg1_video.h>
#include "rdvd_keycheck_vectors.h"
struct input { FILE *file; unsigned reads, fail_at; };
static unsigned failures;
static uint32_t naive_skipped;
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "FAIL line %u: %s\n", (unsigned)__LINE__, #x); failures++; } } while (0)
static bool read_sector(void *opaque, uint32_t lba, uint8_t sector[2048])
{
   struct input *in = (struct input*)opaque;
   if (++in->reads == in->fail_at)
      return false;
   return !fseek(in->file, (long)lba * 2048, SEEK_SET)
         && fread(sector, 1, 2048, in->file) == 2048;
}
static bool cancel_now(void *opaque)
{
   (void)opaque;
   return true;
}
static bool read_fixture(void *opaque, uint32_t lba, uint8_t sector[2048])
{
   if (lba)
      return false;
   memcpy(sector, opaque, 2048);
   return true;
}
static bool read_pair(void *opaque, uint32_t lba, uint8_t sector[2048])
{
   if (lba > 1)
      return false;
   memcpy(sector, (const uint8_t*)opaque + 2048U * lba, 2048);
   return true;
}
static unsigned naive_picture(const uint8_t input[2048], const uint8_t key[5],
      uint32_t *errors, uint32_t *complete)
{
   rmpeg1_ps_t *ps = rmpeg1_ps_init(0);
   rmpeg1_video_t *v = rmpeg1_video_init();
   uint8_t *sector = (uint8_t*)malloc(2048);
   rmpeg1_ps_packet_t packet;
   rmpeg1_video_frame_t frame;
   unsigned frames = 0;
   REQUIRE(ps && v && sector);
   if (ps && v && sector)
   {
      memcpy(sector, input, 2048);
      rdvd_css_unscramble(sector, key);
      rmpeg1_ps_write(ps, sector, 2048);
      while (rmpeg1_ps_next(ps, &packet))
         if (packet.type == RMPEG1_PS_VIDEO)
         {
            rmpeg1_video_write(v, packet.data, packet.size);
            while (rmpeg1_video_decode(v, &frame))
               frames++;
         }
      rmpeg1_video_flush(v);
      while (rmpeg1_video_decode(v, &frame))
         frames++;
      *errors = rmpeg1_video_errors(v);
      *complete = rmpeg1_video_complete_i(v);
      naive_skipped = rmpeg1_video_skipped(v);
   }
   free(sector);
   rmpeg1_video_free(v);
   rmpeg1_ps_free(ps);
   return frames;
}
static void fixtures(rdvd_keycheck_t *c)
{
   uint8_t *sector = (uint8_t*)malloc(4096);
   uint8_t key[5] = {9,46,83,120,157};
   uint8_t wrong[5];
   unsigned i, wrong_frames = 0;
   uint32_t errors = 0, complete = 0;
   REQUIRE(sector != NULL);
   if (!sector)
      return;
   REQUIRE(rdvd_keycheck_verify(c, read_fixture, (void*)keycheck_good,
            key, 0, 1, NULL, NULL) == RDVD_KEYCHECK_VALID);
   REQUIRE(naive_picture(keycheck_missing, key, &errors, &complete) == 1);
   REQUIRE(errors == 0 && complete == 0);
   REQUIRE(rdvd_keycheck_verify(c, read_fixture, (void*)keycheck_missing,
            key, 0, 1, NULL, NULL) == RDVD_KEYCHECK_INVALID);
   for (i = 0; i < 5; i++)
   {
      memcpy(wrong, key, 5);
      wrong[i] ^= 1;
      if (naive_picture(keycheck_good, wrong, &errors, &complete) && errors)
         wrong_frames++;
      REQUIRE(rdvd_keycheck_verify(c, read_fixture, (void*)keycheck_good,
               wrong, 0, 1, NULL, NULL) == RDVD_KEYCHECK_INVALID);
   }
   REQUIRE(wrong_frames > 0);
   REQUIRE(naive_picture(keycheck_open, key, &errors, &complete) == 1);
   REQUIRE(errors == 0 && naive_skipped == 1 && complete == 1);
   REQUIRE(rdvd_keycheck_verify(c, read_fixture, (void*)keycheck_open,
            key, 0, 1, NULL, NULL) == RDVD_KEYCHECK_VALID);
   REQUIRE(rdvd_keycheck_verify(c, read_pair, (void*)keycheck_split,
            key, 0, 2, NULL, NULL) == RDVD_KEYCHECK_VALID);
   /* The cipher I proof precedes unrelated damaged future content. */
   memcpy(sector, keycheck_good, 2048);
   memcpy(sector + 2048, keycheck_good, 2048);
   sector[2048 + 512] ^= 0xff;
   REQUIRE(rdvd_keycheck_verify(c, read_pair, sector,
            key, 0, 2, NULL, NULL) == RDVD_KEYCHECK_VALID);
   memcpy(sector, keycheck_good, 2048);
   REQUIRE(rdvd_css_unscramble(sector, key));
   REQUIRE(rdvd_keycheck_verify(c, read_fixture, sector,
            wrong, 0, 1, NULL, NULL) == RDVD_KEYCHECK_INVALID);
   /* Clear I plus protected private/audio data must never prove a key. */
   memcpy(sector + 2048, keycheck_good, 2048);
   sector[2048 + 17] = 0xbd;
   REQUIRE(rdvd_keycheck_verify(c, read_pair, sector,
            wrong, 0, 2, NULL, NULL) == RDVD_KEYCHECK_INVALID);
   /* Protected I followed by clear video remains a valid mixed layout. */
   memcpy(sector + 2048, sector, 2048);
   memcpy(sector, keycheck_good, 2048);
   REQUIRE(rdvd_keycheck_verify(c, read_pair, sector,
            key, 0, 2, NULL, NULL) == RDVD_KEYCHECK_VALID);
   /* A complete clear I must not validate unrelated protected P data. */
   memcpy(sector, sector + 2048, 2048);
   memcpy(sector + 2048, keycheck_good, 2048);
   {
      unsigned j;
      for (j = 2048 + 23; j < 2048 + 120; j++)
         if (!sector[j] && !sector[j + 1] && sector[j + 2] == 1
               && !sector[j + 3])
         {
            sector[j + 5] = (uint8_t)((sector[j + 5] & 0xc7) | 0x10);
            break;
         }
   }
   REQUIRE(rdvd_keycheck_verify(c, read_pair, sector,
            wrong, 0, 2, NULL, NULL) == RDVD_KEYCHECK_INVALID);
   free(sector);
}
int main(int argc, char **argv)
{
   rdvd_keycheck_t *c = rdvd_keycheck_new();
   struct input in;
   long bytes;
   unsigned count, i;
   uint8_t key[5] = {9,46,83,120,157};
   uint8_t wrong[5];
   REQUIRE(c != NULL);
   if (!c)
      return 2;
   fixtures(c);
   if (argc != 3)
   {
      rdvd_keycheck_free(c);
      printf("DVD keycheck: %u failures\n", failures);
      return failures ? 1 : 0;
   }
   memset(&in, 0, sizeof(in));
   in.file = fopen(argv[1], "rb");
   REQUIRE(in.file != NULL);
   if (!in.file)
   {
      rdvd_keycheck_free(c);
      return 2;
   }
   fseek(in.file, 0, SEEK_END);
   bytes = ftell(in.file);
   count = (unsigned)(bytes / 2048);
   REQUIRE(count > 1 && count <= 256);
   REQUIRE(rdvd_keycheck_verify(c, read_sector, &in, key, 0, count,
            NULL, NULL) == RDVD_KEYCHECK_VALID);
   /* Each candidate byte has an independently wrong negative control;
    * the same context must recover after every failed candidate. */
   for (i = 0; i < 5; i++)
   {
      memcpy(wrong, key, 5);
      wrong[i] ^= 1;
      REQUIRE(rdvd_keycheck_verify(c, read_sector, &in, wrong, 0, count,
               NULL, NULL) == RDVD_KEYCHECK_INVALID);
      REQUIRE(rdvd_keycheck_verify(c, read_sector, &in, key, 0, count,
               NULL, NULL) == RDVD_KEYCHECK_VALID);
   }
   REQUIRE(rdvd_keycheck_verify(c, read_sector, &in, key, 0, 1,
            NULL, NULL) == RDVD_KEYCHECK_INVALID);
   in.fail_at = in.reads + 1;
   REQUIRE(rdvd_keycheck_verify(c, read_sector, &in, key, 0, count,
            NULL, NULL) == RDVD_KEYCHECK_IO);
   in.fail_at = 0;
   REQUIRE(rdvd_keycheck_verify(c, read_sector, &in, key, 0, count,
            cancel_now, NULL) == RDVD_KEYCHECK_CANCELLED);
   REQUIRE(rdvd_keycheck_verify(c, read_sector, &in, key, UINT32_MAX,
            2, NULL, NULL) == RDVD_KEYCHECK_INVALID);
   REQUIRE(rdvd_keycheck_verify(c, read_sector, &in, key, 0, 257,
            NULL, NULL) == RDVD_KEYCHECK_INVALID);
   fclose(in.file);
   in.file = fopen(argv[2], "rb");
   REQUIRE(in.file != NULL);
   if (in.file)
   {
      REQUIRE(rdvd_keycheck_verify(c, read_sector, &in, key, 0, count,
               NULL, NULL) == RDVD_KEYCHECK_INVALID);
      fclose(in.file);
   }
   rdvd_keycheck_free(c);
   printf("DVD keycheck: %u failures\n", failures);
   return failures ? 1 : 0;
}
