/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: MIT
 */
#ifndef RCOMMON_MQ_H
#define RCOMMON_MQ_H
#include <stdint.h>
/* T.88 Annex E probability estimator. High bit in the LPS transition
 * indicates a change of the most probable symbol. */
static const struct
{
   uint16_t qe;
   uint8_t mps, lps;
} rmq_prob[] = {{0x5601, 1, 129}, {0x3401, 2, 6},   {0x1801, 3, 9},    {0x0ac1, 4, 12},
                {0x0521, 5, 29},  {0x0221, 38, 33}, {0x5601, 7, 134},  {0x5401, 8, 14},
                {0x4801, 9, 14},  {0x3801, 10, 14}, {0x3001, 11, 17},  {0x2401, 12, 18},
                {0x1c01, 13, 20}, {0x1601, 29, 21}, {0x5601, 15, 142}, {0x5401, 16, 14},
                {0x5101, 17, 15}, {0x4801, 18, 16}, {0x3801, 19, 17},  {0x3401, 20, 18},
                {0x3001, 21, 19}, {0x2801, 22, 19}, {0x2401, 23, 20},  {0x2201, 24, 21},
                {0x1c01, 25, 22}, {0x1801, 26, 23}, {0x1601, 27, 24},  {0x1401, 28, 25},
                {0x1201, 29, 26}, {0x1101, 30, 27}, {0x0ac1, 31, 28},  {0x09c1, 32, 29},
                {0x08a1, 33, 30}, {0x0521, 34, 31}, {0x0441, 35, 32},  {0x02a1, 36, 33},
                {0x0221, 37, 34}, {0x0141, 38, 35}, {0x0111, 39, 36},  {0x0085, 40, 37},
                {0x0049, 41, 38}, {0x0025, 42, 39}, {0x0015, 43, 40},  {0x0009, 44, 41},
                {0x0005, 45, 42}, {0x0001, 45, 43}, {0x5601, 46, 46}};

struct rmq_decoder
{
   const uint8_t *pos, *end;
   uint32_t a, c;
   unsigned bits;
};

static void rmq_byte(struct rmq_decoder *m)
{
   unsigned next = m->pos + 1 < m->end ? m->pos[1] : 255;
   if (*m->pos == 255 && next > 143)
   {
      m->c += 0xff00;
      m->bits = 8;
   }
   else
   {
      m->bits = *m->pos == 255 ? 7 : 8;
      if (m->pos + 1 < m->end)
         m->pos++;
      m->c += next << (16 - m->bits);
   }
}

static unsigned rmq_symbol(struct rmq_decoder *m, uint8_t *ctx)
{
   unsigned index = *ctx & 127, sign = *ctx & 128;
   unsigned qe = rmq_prob[index].qe, bit = sign >> 7;
   m->a -= qe;
   if ((m->c >> 16) < qe)
   {
      if (m->a < qe)
         *ctx = sign ^ rmq_prob[index].mps;
      else
      {
         bit ^= 1;
         *ctx = sign ^ rmq_prob[index].lps;
      }
      m->a = qe;
   }
   else
   {
      m->c -= qe << 16;
      if (m->a >= 0x8000)
         return bit;
      if (m->a < qe)
      {
         bit ^= 1;
         *ctx = sign ^ rmq_prob[index].lps;
      }
      else
         *ctx = sign ^ rmq_prob[index].mps;
   }
   do
   {
      if (!m->bits)
         rmq_byte(m);
      m->bits--;
      m->a <<= 1;
      m->c <<= 1;
   } while (m->a < 0x8000);
   return bit;
}

#endif
