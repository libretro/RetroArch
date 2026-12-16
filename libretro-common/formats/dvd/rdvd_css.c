/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/*
 * What it implements: CSS authentication, disc/title key handling and sector
 * unscrambling through a caller-supplied device-command callback.
 *
 * What it does not implement: platform device transport, navigation or media
 * decoding.
 */
#include <stdlib.h>
#include <string.h>
#include <formats/rdvd_css.h>
#include "rdvd_css_polynomials.h"
#include "rdvd_css_playerkeys.h"

struct rdvd_css
{
   rdvd_css_command_t command;
   void *opaque;
   uint8_t bus[5], disc[5];
   unsigned agid;
   bool owned, authenticated, disc_valid;
};

typedef struct rdvd_css_stream
{
   uint32_t shift25;
   unsigned low17, high17, carry;
} rdvd_css_stream_t;

/* Fixed cipher facts are represented as Boolean polynomials rather than
 * imported lookup tables. See CSS-PROVENANCE.md. */
static uint8_t rdvd_css_auth_sub(unsigned polynomial, unsigned input)
{
   unsigned subset = input;
   uint8_t result = rdvd_css_auth_polynomial[polynomial][0];
   while (subset)
   {
      result ^= rdvd_css_auth_polynomial[polynomial][subset];
      subset = (subset - 1) & input;
   }
   return result;
}

static unsigned rdvd_css_content_sub(unsigned input)
{
   static const uint8_t monomials[22] = {0,  1,  2,  3,   4,   8,  16, 19,
                                         20, 32, 35, 36,  48,  51, 52, 56,
                                         64, 67, 72, 128, 131, 132};
   static const uint8_t coefficients[22] = {
       51,  64,  8,   93,  80, 13, 224, 192, 192, 100, 192,
       192, 110, 204, 192, 12, 14, 12,  12,  96,  192, 192};
   unsigned i, result = 0;
   for (i = 0; i < 22; i++)
      if ((input & monomials[i]) == monomials[i])
         result ^= coefficients[i];
   return result;
}

static unsigned rdvd_css_reverse_byte(unsigned value)
{
   value = ((value & 0x55) << 1) | ((value >> 1) & 0x55);
   value = ((value & 0x33) << 2) | ((value >> 2) & 0x33);
   return ((value & 15) << 4) | ((value >> 4) & 15);
}

static unsigned rdvd_css_feedback17(unsigned value)
{
   unsigned result = value & 7;
   if (value & 8)
      result ^= 9;
   if (value & 16)
      result ^= 18;
   if (value & 32)
      result ^= 36;
   if (value & 64)
      result ^= 73;
   if (value & 128)
      result ^= 146;
   return result;
}

static void rdvd_css_stream_init(rdvd_css_stream_t *stream,
                                 const uint8_t key[5])
{
   uint32_t seed =
       (uint32_t)key[2] | ((uint32_t)key[3] << 8) | ((uint32_t)key[4] << 16);
   stream->shift25 = (seed << 1) + 8 - (seed & 7);
   stream->low17 = key[0] | 256;
   stream->high17 = key[1];
   stream->carry = 0;
}

static unsigned rdvd_css_stream_byte(rdvd_css_stream_t *stream, bool invert17,
                                     bool invert25)
{
   unsigned lo = stream->low17 & 7;
   unsigned feedback17 = rdvd_css_feedback17(stream->high17);
   unsigned feedback25;
   if (lo & 1)
      feedback17 ^= 36;
   if (lo & 2)
      feedback17 ^= 73;
   if (lo & 4)
      feedback17 ^= 146;
   stream->high17 = stream->low17 >> 1;
   stream->low17 = ((stream->low17 & 1) << 8) | feedback17;
   feedback25 = (unsigned)((stream->shift25 >> 5) ^ (stream->shift25 >> 13) ^
                           (stream->shift25 >> 14) ^ (stream->shift25 >> 17)) &
                255;
   stream->shift25 = (stream->shift25 << 8) | feedback25;
   stream->carry += (rdvd_css_reverse_byte(feedback17) ^ (invert17 ? 255 : 0)) +
                    (rdvd_css_reverse_byte(feedback25) ^ (invert25 ? 255 : 0));
   lo = stream->carry & 255;
   stream->carry >>= 8;
   return lo;
}

bool rdvd_css_auth_key(unsigned kind, unsigned variant,
                       const uint8_t challenge[10], uint8_t key[5])
{
   static const uint8_t permutations[3][10] = {{1, 3, 0, 7, 5, 2, 9, 6, 4, 8},
                                               {6, 1, 9, 3, 8, 5, 7, 4, 0, 2},
                                               {4, 0, 3, 5, 7, 2, 8, 6, 1, 9}};
   static const uint8_t seed_mask[5] = {0xe2, 0xa3, 0x45, 0x10, 0xf4};
   uint8_t state[5], next[5], seed[5], noise[30];
   uint32_t shift25, shift17;
   unsigned i, bit, round, carry = 0, selected = variant, control;
   if (!challenge || !key || kind > 2 || variant > 31)
      return false;
   if (kind == 1)
      selected = 10 ^ ((variant & 1) << 1) ^ ((variant & 2) << 1) ^
                 ((variant & 4) >> 2) ^ ((variant & 8) << 1) ^
                 ((variant & 16) >> 1);
   if (kind == 2)
      selected = 18 ^ ((variant & 1) << 3) ^ ((variant & 2) << 1) ^
                 ((variant & 4) << 2) ^ ((variant & 8) >> 2) ^
                 ((variant & 16) >> 4);
   control = (selected & 1) | ((selected & 2) << 1) | ((selected & 4) << 2) |
             ((selected & 8) << 2) | ((selected & 16) << 3);
   for (i = 0; i < 5; i++)
   {
      state[i] = challenge[permutations[kind][i]];
      seed[i] = challenge[permutations[kind][5 + i]] ^ seed_mask[i];
   }
   shift25 = ((uint32_t)seed[0] << 17) | ((uint32_t)seed[1] << 9) |
             ((uint32_t)(seed[2] & 248) << 1) | 8 | (seed[2] & 7);
   shift17 = ((uint32_t)seed[3] << 9) | 256 | seed[4];
   for (i = 30; i > 0; i--)
   {
      unsigned value = 0;
      for (bit = 0; bit < 8; bit++)
      {
         unsigned a = (unsigned)((shift25 >> 24) ^ (shift25 >> 21) ^
                                 (shift25 >> 20) ^ (shift25 >> 12)) &
                      1;
         unsigned b = (unsigned)((shift17 >> 16) ^ (shift17 >> 2)) & 1;
         unsigned sum = (a ^ 1) + (b ^ 1) + carry;
         shift25 = (shift25 << 1) | a;
         shift17 = (shift17 << 1) | b;
         value |= (sum & 1) << bit;
         carry = sum >> 1;
      }
      noise[i - 1] = (uint8_t)value;
   }
   for (round = 0; round < 6; round++)
   {
      for (i = 0; i < 5; i++)
      {
         unsigned x = state[i] ^ noise[(5 - round) * 5 + i];
         x = rdvd_css_auth_sub(0, x) ^ 255 ^ control;
         x = rdvd_css_auth_sub(1, x) ^ (i == 4 ? 0 : state[i + 1]);
         if (round == 2 || round == 3)
            x = rdvd_css_auth_sub(2, x);
         next[i] = (uint8_t)x;
      }
      if (round != 5)
         next[4] ^= next[0];
      memcpy(state, next, sizeof(state));
   }
   memcpy(key, state, sizeof(state));
   return true;
}

bool rdvd_css_decrypt_key(bool title, const uint8_t key[5],
                          const uint8_t encrypted[5], uint8_t clear[5])
{
   rdvd_css_stream_t stream;
   uint8_t mask[5], first[5], result[5];
   unsigned i;
   if (!key || !encrypted || !clear)
      return false;
   rdvd_css_stream_init(&stream, key);
   for (i = 0; i < 5; i++)
      mask[i] = (uint8_t)rdvd_css_stream_byte(&stream, false, title);
   for (i = 4; i > 0; i--)
      first[i] = (uint8_t)(mask[i] ^ rdvd_css_content_sub(encrypted[i]) ^
                           encrypted[i - 1]);
   first[0] =
       (uint8_t)(mask[0] ^ rdvd_css_content_sub(encrypted[0]) ^ first[4]);
   for (i = 4; i > 0; i--)
      result[i] =
          (uint8_t)(mask[i] ^ rdvd_css_content_sub(first[i]) ^ first[i - 1]);
   result[0] = (uint8_t)(mask[0] ^ rdvd_css_content_sub(first[0]));
   memcpy(clear, result, sizeof(result));
   return true;
}

bool rdvd_css_sector_encrypted(const uint8_t sector[2048])
{
   unsigned id, length;
   if (!sector || sector[0] || sector[1] || sector[2] != 1 ||
       sector[3] != 0xba || (sector[4] & 0xc0) != 0x40 || (sector[13] & 7) ||
       sector[14] || sector[15] || sector[16] != 1)
      return false;
   id = sector[17];
   if (id != 0xbd && (id < 0xc0 || id > 0xef))
      return false;
   if ((sector[20] & 0xc0) != 0x80 || !(sector[20] & 0x30))
      return false;
   length = ((unsigned)sector[18] << 8) | sector[19];
   return length >= 3 && length <= 2048 - 20 && sector[22] <= length - 3;
}

bool rdvd_css_unscramble(uint8_t sector[2048], const uint8_t key[5])
{
   rdvd_css_stream_t stream;
   uint8_t salt[5];
   unsigned i;
   if (!sector)
      return false;
   if (!(sector[20] & 48))
      return true;
   if (!key)
      return false;
   for (i = 0; i < 5; i++)
      salt[i] = key[i] ^ sector[84 + i];
   rdvd_css_stream_init(&stream, salt);
   for (i = 128; i < 2048; i++)
      sector[i] = (uint8_t)(rdvd_css_content_sub(sector[i]) ^
                            rdvd_css_stream_byte(&stream, true, false));
   sector[20] &= (uint8_t)~48;
   return true;
}

static unsigned rdvd_css_recovery17(unsigned *state)
{
   unsigned low = *state >> 8, high = *state & 255;
   unsigned feedback = rdvd_css_feedback17(high);
   if (low & 1)
      feedback ^= 36;
   if (low & 2)
      feedback ^= 73;
   if (low & 4)
      feedback ^= 146;
   *state = ((low & 1) << 16) | (feedback << 8) | (low >> 1);
   return rdvd_css_reverse_byte(feedback) ^ 255;
}

static unsigned rdvd_css_reverse17(unsigned state)
{
   unsigned low = ((state & 255) << 1) | (state >> 16);
   unsigned feedback = (state >> 8) & 255, high;
   if (low & 1)
      feedback ^= 36;
   if (low & 2)
      feedback ^= 73;
   if (low & 4)
      feedback ^= 146;
   high = feedback & 7;
   if (feedback & 8)
      high ^= 9;
   if (feedback & 16)
      high ^= 18;
   if (feedback & 32)
      high ^= 36;
   if (feedback & 64)
      high ^= 72;
   if (feedback & 128)
      high ^= 144;
   return (low << 8) | high;
}

static unsigned rdvd_css_feedback25(uint32_t state)
{
   return (unsigned)((state >> 5) ^ (state >> 13) ^ (state >> 14) ^
                     (state >> 17)) &
          255;
}

static uint32_t rdvd_css_reverse25(uint32_t state)
{
   uint32_t previous = state >> 8;
   unsigned bit;
   for (bit = 0; bit < 8; bit++)
      if (((rdvd_css_feedback25(previous) ^ state) >> bit) & 1)
         previous |= (uint32_t)1 << (17 + bit);
   return previous;
}

static bool rdvd_css_verify_plaintext(const uint8_t sector[2048], size_t offset,
                                      const uint8_t *plaintext, size_t bytes,
                                      const uint8_t key[5])
{
   rdvd_css_stream_t stream;
   uint8_t salt[5];
   size_t i;
   for (i = 0; i < 5; i++)
      salt[i] = key[i] ^ sector[84 + i];
   rdvd_css_stream_init(&stream, salt);
   for (i = 128; i < offset; i++)
      rdvd_css_stream_byte(&stream, true, false);
   for (i = 0; i < bytes; i++)
      if ((rdvd_css_content_sub(sector[offset + i]) ^ plaintext[i]) !=
          rdvd_css_stream_byte(&stream, true, false))
         return false;
   return true;
}

bool rdvd_css_recover_title_key(const uint8_t sector[2048], size_t offset,
                                const uint8_t *plaintext, size_t bytes,
                                uint8_t key[5])
{
   uint8_t wanted[8], feedback[8], candidate_key[5], found_key[5];
   unsigned candidate, initial_carry, high_bit, i;
   bool found = false;
   if (!key)
      return false;
   memset(key, 0, 5);
   if (!sector || !plaintext || offset < 128 || offset > 2048 || bytes < 16 ||
       bytes > 2048 - offset || !(sector[20] & 48))
      return false;
   for (i = 0; i < 8; i++)
      wanted[i] =
          (uint8_t)(rdvd_css_content_sub(sector[offset + i]) ^ plaintext[i]);
   /* Enumerate current states; only surviving states need reversing to
    * the sector's initial salt. This bounds work for late padding spans. */
   for (candidate = 0; candidate < 131072; candidate++)
      for (initial_carry = 0; initial_carry < 2; initial_carry++)
      {
         unsigned state17 = candidate, carry = initial_carry;
         for (i = 0; i < 8; i++)
         {
            unsigned part17 = rdvd_css_recovery17(&state17);
            unsigned part25 = (wanted[i] - part17 - carry) & 255;
            carry = (part17 + part25 + carry) >> 8;
            feedback[i] = (uint8_t)rdvd_css_reverse_byte(part25);
         }
         for (high_bit = 0; high_bit < 2; high_bit++)
         {
            uint32_t state25 = ((uint32_t)high_bit << 24) |
                               ((uint32_t)feedback[0] << 16) |
                               ((uint32_t)feedback[1] << 8) | feedback[2];
            uint32_t seed;
            size_t reverse;
            for (i = 3; i < 8; i++)
            {
               if (rdvd_css_feedback25(state25) != feedback[i])
                  break;
               state25 = ((state25 << 8) | feedback[i]) & 0x1ffffffu;
            }
            if (i != 8)
               continue;
            state17 = candidate;
            for (reverse = 128; reverse < offset; reverse++)
               state17 = rdvd_css_reverse17(state17);
            if (!(state17 & 0x10000u))
               continue;
            for (reverse = 0; reverse < offset - 128 + 8; reverse++)
               state25 = rdvd_css_reverse25(state25);
            if (!(state25 & 8))
               continue;
            seed = (state25 & 7) | ((state25 >> 1) & 0xfffff8u);
            candidate_key[0] = (uint8_t)((state17 >> 8) ^ sector[84]);
            candidate_key[1] = (uint8_t)(state17 ^ sector[85]);
            candidate_key[2] = (uint8_t)(seed ^ sector[86]);
            candidate_key[3] = (uint8_t)((seed >> 8) ^ sector[87]);
            candidate_key[4] = (uint8_t)((seed >> 16) ^ sector[88]);
            if (!rdvd_css_verify_plaintext(sector, offset, plaintext, bytes,
                                           candidate_key))
               continue;
            if (found && memcmp(found_key, candidate_key, 5))
               return false;
            memcpy(found_key, candidate_key, 5);
            found = true;
         }
      }
   if (found)
      memcpy(key, found_key, 5);
   return found;
}

/* Produce exactly the same explicit plaintext guesses for recovery and
 * cheap verification of independently obtained keys. No guess is proof. */
static bool rdvd_css_sector_hint(const uint8_t sector[2048], unsigned hint,
      uint8_t plaintext[16], size_t *offset)
{
   size_t period, best_period = 0, best_run = 0, i, padding;
   if (hint == 0)
   {
      for (period = 1; period <= 48; period++)
      {
         size_t start = 128 - period;
         while (start > 32 && sector[start - 1] == sector[start - 1 + period])
            start--;
         if (128 - start >= 4 && 128 - start >= 2 * period
               && 128 - start > best_run)
         {
            best_run = 128 - start;
            best_period = period;
         }
      }
      if (!best_period)
         return false;
      for (i = 0; i < 16; i++)
         plaintext[i] = sector[128 - best_period + i % best_period];
      *offset = 128;
      return true;
   }
   memset(plaintext, 255, 16);
   if (hint == 1)
   {
      unsigned length;
      if (!rdvd_css_sector_encrypted(sector))
         return false;
      padding = 20 + (((unsigned)sector[18] << 8) | sector[19]);
      if (padding < 128 || padding > 2048 - 16)
         return false;
      length = (unsigned)(2048 - padding - 6);
      plaintext[0] = plaintext[1] = 0;
      plaintext[2] = 1;
      plaintext[3] = 0xbe;
      plaintext[4] = (uint8_t)(length >> 8);
      plaintext[5] = (uint8_t)length;
      *offset = padding;
      return true;
   }
   *offset = 2048 - 16;
   return hint == 2;
}

bool rdvd_css_check_sector_key(const uint8_t sector[2048],
      const uint8_t key[5])
{
   uint8_t plaintext[16];
   size_t offset;
   unsigned hint;
   if (!sector || !key || !(sector[20] & 48))
      return false;
   for (hint = 0; hint < 3; hint++)
      if (rdvd_css_sector_hint(sector, hint, plaintext, &offset)
            && rdvd_css_verify_plaintext(sector, offset, plaintext, 16, key))
         return true;
   return false;
}

bool rdvd_css_recover_sector_key(const uint8_t sector[2048], uint8_t key[5])
{
   uint8_t plaintext[16];
   size_t offset;
   unsigned hint;
   if (!key)
      return false;
   memset(key, 0, 5);
   if (!sector || !(sector[20] & 48))
      return false;
   for (hint = 0; hint < 3; hint++)
      if (rdvd_css_sector_hint(sector, hint, plaintext, &offset)
            && rdvd_css_recover_title_key(sector, offset, plaintext, 16, key))
         return true;
   return false;
}

static bool rdvd_css_transfer(rdvd_css_t *css, uint8_t opcode, unsigned format,
                              uint32_t lba, enum rdvd_css_direction direction,
                              void *data, size_t size)
{
   uint8_t cdb[12];
   size_t transferred = 0;
   memset(cdb, 0, sizeof(cdb));
   cdb[0] = opcode;
   cdb[2] = (uint8_t)(lba >> 24);
   cdb[3] = (uint8_t)(lba >> 16);
   cdb[4] = (uint8_t)(lba >> 8);
   cdb[5] = (uint8_t)lba;
   cdb[8] = (uint8_t)(size >> 8);
   cdb[9] = (uint8_t)size;
   cdb[10] = (uint8_t)((css->owned ? css->agid << 6 : 0) |
                       (opcode == 0xad ? 0 : format));
   if (opcode == 0xad)
      cdb[7] = (uint8_t)format;
   return css->command(css->opaque, cdb, direction, data, size, &transferred) &&
          transferred == size;
}

static void rdvd_css_release(rdvd_css_t *css)
{
   if (css->owned)
      rdvd_css_transfer(css, 0xa4, 0x3f, 0, RDVD_CSS_NONE, NULL, 0);
   css->owned = css->authenticated = css->disc_valid = false;
   memset(css->bus, 0, sizeof(css->bus));
   memset(css->disc, 0, sizeof(css->disc));
}

rdvd_css_t *rdvd_css_new(rdvd_css_command_t command, void *opaque)
{
   rdvd_css_t *css;
   if (!command)
      return NULL;
   css = (rdvd_css_t *)calloc(1, sizeof(*css));
   if (css)
   {
      css->command = command;
      css->opaque = opaque;
   }
   return css;
}

void rdvd_css_free(rdvd_css_t *css)
{
   if (!css)
      return;
   rdvd_css_release(css);
   free(css);
}

bool rdvd_css_authenticate(rdvd_css_t *css, const uint8_t challenge[10])
{
   uint8_t response[16], wire[16], first[5], second[5], trial[5], seed[10];
   unsigned i, variant;
   if (!css || !challenge)
      return false;
   rdvd_css_release(css);
   memset(response, 0, sizeof(response));
   if (!rdvd_css_transfer(css, 0xa4, 0, 0, RDVD_CSS_READ, response, 8))
      return false;
   css->agid = response[7] >> 6;
   css->owned = true;
   if (response[0] || response[1] != 6)
      goto failure;
   memset(wire, 0, sizeof(wire));
   wire[1] = 14;
   for (i = 0; i < 10; i++)
      wire[4 + i] = challenge[9 - i];
   if (!rdvd_css_transfer(css, 0xa3, 1, 0, RDVD_CSS_WRITE, wire, 16))
      goto failure;
   memset(response, 0, sizeof(response));
   if (!rdvd_css_transfer(css, 0xa4, 2, 0, RDVD_CSS_READ, response, 12) ||
       response[0] || response[1] != 10)
      goto failure;
   for (i = 0; i < 5; i++)
      first[i] = response[8 - i];
   for (variant = 0; variant < 32; variant++)
   {
      rdvd_css_auth_key(0, variant, challenge, trial);
      if (!memcmp(first, trial, 5))
         break;
   }
   if (variant == 32)
      goto failure;
   memset(response, 0, sizeof(response));
   if (!rdvd_css_transfer(css, 0xa4, 1, 0, RDVD_CSS_READ, response, 16) ||
       response[0] || response[1] != 14)
      goto failure;
   for (i = 0; i < 10; i++)
      seed[i] = response[13 - i];
   rdvd_css_auth_key(1, variant, seed, second);
   memset(wire, 0, sizeof(wire));
   wire[1] = 10;
   for (i = 0; i < 5; i++)
      wire[4 + i] = second[4 - i];
   if (!rdvd_css_transfer(css, 0xa3, 3, 0, RDVD_CSS_WRITE, wire, 12))
      goto failure;
   memcpy(seed, first, 5);
   memcpy(seed + 5, second, 5);
   rdvd_css_auth_key(2, variant, seed, css->bus);
   css->authenticated = true;
   return true;
failure:
   rdvd_css_release(css);
   return false;
}

bool rdvd_css_disc_key(rdvd_css_t *css, const rdvd_css_key_t *player_keys,
                       size_t count)
{
   uint8_t *response;
   uint8_t candidate[5], check[5];
   size_t i, slot, k;
   bool success = false;
   if (!css || !css->authenticated || (!player_keys && count))
      return false;
   css->disc_valid = false;
   if (!player_keys)
   {
      player_keys = rdvd_css_published_keys;
      count =
          sizeof(rdvd_css_published_keys) / sizeof(rdvd_css_published_keys[0]);
   }
   response = (uint8_t *)malloc(2052);
   if (!response)
      return false;
   memset(response, 0, 2052);
   if (!rdvd_css_transfer(css, 0xad, 2, 0, RDVD_CSS_READ, response, 2052) ||
       response[0] != 8 || response[1] != 2)
      goto done;
   for (i = 0; i < 2048; i++)
      response[4 + i] ^= css->bus[4 - i % 5];
   for (k = 0; k < count && !success; k++)
      for (slot = 1; slot < 409; slot++)
      {
         rdvd_css_decrypt_key(false, player_keys[k], response + 4 + slot * 5,
                              candidate);
         rdvd_css_decrypt_key(false, candidate, response + 4, check);
         if (!memcmp(candidate, check, 5))
         {
            memcpy(css->disc, candidate, 5);
            css->disc_valid = success = true;
            break;
         }
      }
done:
   memset(response, 0, 2052);
   free(response);
   return success;
}

bool rdvd_css_title_key(rdvd_css_t *css, uint32_t lba, uint8_t key[5])
{
   uint8_t response[12], encrypted[5];
   unsigned i, nonzero = 0;
   if (key)
      memset(key, 0, 5);
   if (!css || !key || !css->authenticated || !css->disc_valid)
      return false;
   memset(response, 0, sizeof(response));
   if (!rdvd_css_transfer(css, 0xa4, 4, lba, RDVD_CSS_READ, response, 12) ||
       response[0] || response[1] != 10)
      return false;
   for (i = 0; i < 5; i++)
   {
      encrypted[i] = response[5 + i] ^ css->bus[4 - i];
      nonzero |= encrypted[i];
   }
   if (!nonzero)
      return true;
   return rdvd_css_decrypt_key(true, css->disc, encrypted, key);
}

bool rdvd_css_key_lookup(const rdvd_css_key_range_t *ranges, size_t count,
                         uint32_t lba, uint8_t key[5])
{
   size_t i;
   const uint8_t *found = NULL;
   if (!key)
      return false;
   memset(key, 0, 5);
   if (!ranges)
      return false;
   for (i = 0; i < count; i++)
   {
      if (ranges[i].first_lba > ranges[i].last_lba)
         return false;
      if (lba >= ranges[i].first_lba && lba <= ranges[i].last_lba)
      {
         if (found)
            return false;
         found = ranges[i].key;
      }
   }
   if (!found)
      return false;
   memcpy(key, found, 5);
   return true;
}
