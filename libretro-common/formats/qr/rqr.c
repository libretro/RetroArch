/* Model 2 QR codec. See README.md for lineage and license notices. */
#include "rqr_internal.h"
#include <string.h>

/* ISO/IEC 18004 block parameters, versions 1..40 in L,M,Q,H order.
 * Each pair gives the number of blocks and check bytes per block. */
static const uint8_t qr_blocks[40][8] = {
   { 1, 7,   1,10,   1,13,   1,17},
   { 1,10,   1,16,   1,22,   1,28},
   { 1,15,   1,26,   2,18,   2,22},
   { 1,20,   2,18,   2,26,   4,16},
   { 1,26,   2,24,   4,18,   4,22},
   { 2,18,   4,16,   4,24,   4,28},
   { 2,20,   4,18,   6,18,   5,26},
   { 2,24,   4,22,   6,22,   6,26},
   { 2,30,   5,22,   8,20,   8,24},
   { 4,18,   5,26,   8,24,   8,28},
   { 4,20,   5,30,   8,28,  11,24},
   { 4,24,   8,22,  10,26,  11,28},
   { 4,26,   9,22,  12,24,  16,22},
   { 4,30,   9,24,  16,20,  16,24},
   { 6,22,  10,24,  12,30,  18,24},
   { 6,24,  10,28,  17,24,  16,30},
   { 6,28,  11,28,  16,28,  19,28},
   { 6,30,  13,26,  18,28,  21,28},
   { 7,28,  14,26,  21,26,  25,26},
   { 8,28,  16,26,  20,30,  25,28},
   { 8,28,  17,26,  23,28,  25,30},
   { 9,28,  17,28,  23,30,  34,24},
   { 9,30,  18,28,  25,30,  30,30},
   {10,30,  20,28,  27,30,  32,30},
   {12,26,  21,28,  29,30,  35,30},
   {12,28,  23,28,  34,28,  37,30},
   {12,30,  25,28,  34,30,  40,30},
   {13,30,  26,28,  35,30,  42,30},
   {14,30,  28,28,  38,30,  45,30},
   {15,30,  29,28,  40,30,  48,30},
   {16,30,  31,28,  43,30,  51,30},
   {17,30,  33,28,  45,30,  54,30},
   {18,30,  35,28,  48,30,  57,30},
   {19,30,  37,28,  51,30,  60,30},
   {19,30,  38,28,  53,30,  63,30},
   {20,30,  40,28,  56,30,  66,30},
   {21,30,  43,28,  59,30,  70,30},
   {22,30,  45,28,  62,30,  74,30},
   {24,30,  47,28,  65,30,  77,30},
   {25,30,  49,28,  68,30,  81,30},
};

struct qr_layout
{
   int side, blocks, parity, words, short_count, stride;
   uint8_t axis[177];
};

/* Both directions use block order internally. Short blocks come first. */
static int qr_layout_init(struct qr_layout *q, int v, int level)
{
   int i, j, count = v / 7 + 2;
   int step = v == 32 ? 26 : 2 * ((2 * v + count) / (count - 1));
   int bits = 16 * v * v + 128 * v + 64;

   q->side   = 17 + 4 * v;
   q->blocks = qr_blocks[v-1][2*level];
   q->parity = qr_blocks[v-1][2*level+1];
   if (v > 1)
      bits -= (25 * count - 10) * count - 55;
   if (v >= 7)
      bits -= 36;
   q->words       = bits / 8;
   q->stride      = q->words / q->blocks;
   q->short_count = q->blocks - q->words % q->blocks;
   memset(q->axis, 0, q->side * sizeof(q->axis[0]));
   if (v > 1)
      for (i = 0; i < count; i++)
      {
         int center = i ? q->side - 7 - (count - 1 - i) * step : 6;
         for (j = -2; j <= 2; j++)
            q->axis[center+j] = j == 0 ? 1 : (j*j == 1 ? 2 : 3);
      }
   return q->words - q->blocks * q->parity;
}

static int qr_start(const struct qr_layout *q, int b)
{
   return b * q->stride + (b > q->short_count ? b - q->short_count : 0);
}

/* Map transmitted columns straight to their block, including the
 * partial column immediately before the parity bytes. */
static int qr_offset(const struct qr_layout *q, int word)
{
   int end = q->words - q->blocks * q->parity;
   int full = (q->stride - q->parity) * q->blocks;
   if (word < full)
      return qr_start(q, word % q->blocks) + word / q->blocks;
   if (word < end)
      return qr_start(q, q->short_count + word - full) + q->stride - q->parity;
   word -= end;
   return qr_start(q, word % q->blocks + 1) - q->parity + word / q->blocks;
}

static int qr_get(const rqr_grid_t *g, int pos)
{
   return (g->bytes[1 + pos / 8] >> (pos % 8)) & 1;
}

static void qr_set(rqr_grid_t *g, int pos, int value)
{
   uint8_t *p = g->bytes + 1 + pos / 8;
   unsigned bit = 1u << (pos % 8);
   *p = (uint8_t)((*p & ~bit) | (value ? bit : 0));
}

static unsigned qr_bch(unsigned value, int shift, unsigned divisor)
{
   unsigned x = value << shift;
   int i;
   for (i = 5; i >= 0; i--)
      if (x & (1u << (i + shift)))
         x ^= divisor << i;
   return (value << shift) | x;
}

static unsigned qr_format(int level, int mask)
{
   return qr_bch((level ^ 1) * 8 + mask, 10, 0x537) ^ 0x5412;
}

static int qr_format_pos(int n, int copy, int i)
{
   if (copy)
      return i < 8 ? 8*n + n-1-i : (n-15+i)*n + 8;
   if (i <= 7)
      return (i + (i >= 6))*n + 8;
   return 8*n + 14-i + (i == 8);
}

static int qr_read_format(const struct rqr_source *g, int n)
{
   int copy, i, f;
   for (copy = 0; copy < 2; copy++)
   {
      unsigned bits = 0;
      for (i = 0; i < 15; i++)
         bits |= g->read(g->ctx, qr_format_pos(n, copy, i)) << i;
      for (f = 0; f < 32; f++)
      {
         unsigned diff = bits ^ qr_format(f / 8, f % 8);
         int errors = 0;
         while (diff)
         {
            diff &= diff - 1;
            errors++;
         }
         if (errors <= 3)
            return f;
      }
   }
   return -1;
}

static int qr_alignment(const struct qr_layout *q, int x, int y)
{
   /* Three corner intersections belong to finders, not alignment marks. */
   return q->axis[x] && q->axis[y] &&
         !(x <= 8 && (y <= 8 || y >= q->side-9)) &&
         !(y <= 8 && x >= q->side-9);
}

static int qr_reserved(const struct qr_layout *q, int x, int y)
{
   int n = q->side;
   if (x == 6 || y == 6 || qr_alignment(q, x, y))
      return 1;
   if ((x < 9 && (y < 9 || y >= n-8)) || (y < 9 && x >= n-8))
      return 1;
   return n >= 45 && ((x < 6 && y >= n-11) || (y < 6 && x >= n-11));
}

static void qr_patterns(const struct qr_layout *q, rqr_grid_t *g)
{
   int x, y, n = q->side;
   unsigned version = qr_bch((n-17)/4, 12, 0x1f25);
   memset(g->bytes + 1, 0, (n*n + 7)/8);
   g->bytes[0] = (uint8_t)n;
   for (y = 0; y < n; y++)
      for (x = 0; x < n; x++)
      {
         int a = x < n/2 ? x : n-1-x;
         int b = y < n/2 ? y : n-1-y;
         int bit = 0;
         if (a < 8 && b < 8 && (x < 8 || y < 8))
            bit = a < 7 && b < 7 && (!a || !b || a == 6 || b == 6 ||
                  (a >= 2 && a <= 4 && b >= 2 && b <= 4));
         else if (qr_alignment(q, x, y))
            bit = q->axis[x] == 3 || q->axis[y] == 3 ||
                  (q->axis[x] == 1 && q->axis[y] == 1);
         else if (x == 6 || y == 6)
            bit = !((x+y) & 1);
         else if (n >= 45 && ((x < 6 && y >= n-11 && y < n-8) ||
                  (y < 6 && x >= n-11 && x < n-8)))
            bit = (version >> (x < 6 ? 3*x+y-n+11 : 3*y+x-n+11)) & 1;
         if (bit)
            qr_set(g, y*n+x, 1);
      }
   qr_set(g, (n-8)*n+8, 1);
}

static int qr_mask(int mask, int x, int y)
{
   int p = x*y;
   switch (mask)
   {
      case 0: return !((x+y)%2);
      case 1: return !(y%2);
      case 2: return !(x%3);
      case 3: return !((x+y)%3);
      case 4: return !((x/3+y/2)%2);
      case 5: return !(p%6);
      case 6: return !((p%2+p%3)%2);
      default: return !(((x+y)%2+p%3)%2);
   }
}

/* Exactly one grid is supplied. The same zigzag gathers or scatters
 * block bytes, without materialising an interleaved byte stream. */
static void qr_walk(const struct qr_layout *q, const struct rqr_source *src,
      rqr_grid_t *dst, uint8_t *blocks, int mask)
{
   int n = q->side, up = 1, k = 0, offset = 0;
   int right, row, col;
   for (right = n-1; right > 0; right -= 2)
   {
      if (right == 6)
         right--;
      for (row = 0; row < n; row++)
         for (col = 0; col < 2; col++)
         {
            int x = right-col, y = up ? n-1-row : row;
            int pos = y*n+x;
            int bit, shift = 7-k%8;
            if (qr_reserved(q, x, y))
               continue;
            bit = qr_mask(mask, x, y);
            if (k < q->words*8)
            {
               if (shift == 7)
               {
                  offset = qr_offset(q, k/8);
                  if (src)
                     blocks[offset] = 0;
               }
               if (src)
                  blocks[offset] |= (src->read(src->ctx, pos) ^ bit) << shift;
               else
                  bit ^= (blocks[offset] >> shift) & 1;
            }
            if (dst)
               qr_set(dst, pos, bit);
            k++;
         }
      up = !up;
   }
}

/* QR Reed-Solomon blocks over GF(256), primitive polynomial 0x11d. */
static unsigned qr_mul(unsigned a, unsigned b)
{
   unsigned product = 0;
   while (b)
   {
      if (b & 1)
         product ^= a;
      b >>= 1;
      a = (a << 1) ^ ((a & 128) ? 0x11d : 0);
   }
   return product;
}

static unsigned qr_inverse(unsigned a)
{
   unsigned x = 1;
   int i;
   for (i = 0; i < 7; i++)
      x = qr_mul(qr_mul(x, x), a);
   return qr_mul(x, x);
}

static void qr_generator(uint8_t *gen, int size)
{
   int i, j;
   unsigned root = 1;
   gen[0] = 1;
   for (i = 1; i <= size; i++)
   {
      gen[i] = 0;
      for (j = i; j > 0; j--)
         gen[j] ^= (uint8_t)qr_mul(gen[j-1], root);
      root = qr_mul(root, 2);
   }
}

static void qr_parity(uint8_t *data, int count, const uint8_t *gen, int size)
{
   uint8_t *tail = data + count;
   int i, j;
   memset(tail, 0, size);
   for (i = 0; i < count; i++)
   {
      unsigned lead = data[i] ^ tail[0];
      for (j = 0; j < size; j++)
         tail[j] = (uint8_t)((j+1 < size ? tail[j+1] : 0) ^
               qr_mul(lead, gen[j+1]));
   }
}

static int qr_syndromes(const uint8_t *block, int len, int size, uint8_t *s)
{
   unsigned root = 1, any = 0;
   int i, j;
   for (i = 0; i < size; i++)
   {
      unsigned value = 0;
      for (j = 0; j < len; j++)
         value = qr_mul(root, value) ^ block[j];
      s[i] = (uint8_t)value;
      any |= value;
      root = qr_mul(root, 2);
   }
   return any != 0;
}

static int qr_correct(uint8_t *block, int len, int size)
{
   uint8_t s[30], locator[31] = {1}, prev[31] = {1}, saved[31];
   int i, j, degree = 0, gap = 1, found = 0;
   unsigned last = 1, root = 1;
   if (!qr_syndromes(block, len, size, s))
      return 1;

   /* Berlekamp-Massey, coefficients in ascending order. */
   for (i = 0; i < size; i++)
   {
      unsigned delta = s[i];
      for (j = 1; j <= degree; j++)
         delta ^= qr_mul(locator[j], s[i-j]);
      if (delta)
      {
         unsigned factor = qr_mul(delta, qr_inverse(last));
         memcpy(saved, locator, sizeof(saved));
         for (j = gap; j <= size; j++)
            locator[j] ^= (uint8_t)qr_mul(prev[j-gap], factor);
         if (2*degree <= i)
         {
            degree = i+1-degree;
            if (degree*2 > size)
               return 0;
            memcpy(prev, saved, sizeof(prev));
            last = delta;
            gap = 0;
         }
      }
      gap++;
   }

   /* At each root, divide out that factor. Applying the remaining
    * factors to the syndromes isolates the magnitude at this position. */
   for (i = len-1; i >= 0 && found < degree; i--)
   {
      unsigned value = 1, denom = 1, num = s[degree-1];
      for (j = 1; j <= degree; j++)
         value = qr_mul(value, root) ^ locator[j];
      if (!value)
      {
         unsigned coeff = 1;
         for (j = 1; j < degree; j++)
         {
            coeff = locator[j] ^ qr_mul(coeff, root);
            num ^= qr_mul(coeff, s[degree-1-j]);
            denom = qr_mul(denom, root) ^ coeff;
         }
         if (!denom)
            return 0;
         block[i] ^= (uint8_t)qr_mul(num, qr_inverse(denom));
         found++;
      }
      root = qr_mul(root, 2);
   }
   return found == degree && !qr_syndromes(block, len, size, s);
}

static int qr_score(const rqr_grid_t *grid, int n)
{
   int dir, i, j, dark = 0, penalty = 0;
   for (dir = 0; dir < 2; dir++)
      for (i = 0; i < n; i++)
      {
         int prev = -1, run = 0;
         unsigned window = 0;
         for (j = 0; j < n; j++)
         {
            int p = dir ? j*n+i : i*n+j;
            int bit = qr_get(grid, p);
            run = prev == bit ? run+1 : 1;
            if (run >= 5)
               penalty += run == 5 ? 3 : 1;
            window = ((window << 1) | bit) & 2047;
            if (j >= 10 && (window == 0x5d0 || window == 0x05d))
               penalty += 40;
            if (!dir)
            {
               dark += bit;
               if (i && j && prev == bit && qr_get(grid, p-n) == bit &&
                     qr_get(grid, p-n-1) == bit)
                  penalty += 3;
            }
            prev = bit;
         }
      }
   dark = 20*dark - 10*n*n;
   return penalty + 10*((dark < 0 ? -dark : dark)/(n*n));
}

static void qr_place(const struct qr_layout *q, rqr_grid_t *grid,
      uint8_t *words, int level, int mask)
{
   unsigned format = qr_format(level, mask);
   int i, copy;
   for (copy = 0; copy < 2; copy++)
      for (i = 0; i < 15; i++)
         qr_set(grid, qr_format_pos(q->side, copy, i), (format >> i) & 1);
   qr_walk(q, NULL, grid, words, mask);
}

bool rqr_encode(rqr_grid_t *grid, rqr_grid_t *scratch,
      const uint8_t *bytes, size_t length, enum rqr_ecc ecc)
{
   struct qr_layout q;
   uint8_t gen[31];
   int v, b, i, mask, best = 0, lowest = 0, pos = 0;
   int len, header;
   if (!grid || !scratch || grid == scratch || (!bytes && length)
         || length > 2953 || (unsigned)ecc > RQR_HIGH)
      return false;
   len = (int)length;
   for (v = 1; v <= 40; v++)
      if (qr_layout_init(&q, v, ecc) >= len + (v < 10 ? 2 : 3))
         break;
   if (v > 40)
      return false;

   /* Byte mode leaves a four-bit offset. Join adjacent nibbles directly
    * into the block, ending with the four zero terminator bits. */
   header = v < 10 ? 1 : 2;
   qr_generator(gen, q.parity);
   for (b = 0; b < q.blocks; b++)
   {
      uint8_t *block = scratch->bytes + qr_start(&q, b);
      int count = q.stride + (b >= q.short_count) - q.parity;
      for (i = 0; i < count; i++, pos++)
      {
         int k = pos - header;
         if (!pos)
            block[i] = (uint8_t)(0x40 | (len >> (header*8-4)));
         else if (k < 0)
            block[i] = (uint8_t)(len >> 4);
         else if (k <= len)
            block[i] = (uint8_t)(((k ? bytes[k-1] : len) << 4) |
                  (k < len ? bytes[k] >> 4 : 0));
         else
            block[i] = (k-len)%2 ? 0xec : 0x11;
      }
      qr_parity(block, count, gen, q.parity);
   }
   qr_patterns(&q, grid);
   for (mask = 0; mask < 8; mask++)
   {
      int score;
      qr_place(&q, grid, scratch->bytes, ecc, mask);
      score = qr_score(grid, q.side);
      if (!mask || score < lowest)
      {
         lowest = score;
         best   = mask;
      }
   }
   if (best != 7)
      qr_place(&q, grid, scratch->bytes, ecc, best);
   return true;
}

struct qr_reader
{
   const struct qr_layout *layout;
   const uint8_t *words;
   int remaining, block, end, pos, shift;
};

static int qr_take(struct qr_reader *r, int count)
{
   int value = 0;
   if (count > r->remaining)
      return -1;
   r->remaining -= count;
   while (count--)
   {
      if (r->pos == r->end)
      {
         r->pos += r->layout->parity;
         r->block++;
         r->end = qr_start(r->layout, r->block+1) - r->layout->parity;
      }
      value = 2*value + ((r->words[r->pos] >> r->shift) & 1);
      if (--r->shift < 0)
      {
         r->pos++;
         r->shift = 7;
      }
   }
   return value;
}

static int qr_unpack(struct qr_reader *r, int version, uint8_t *out)
{
   static const char alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
   int group = (version >= 10) + (version >= 27);
   int used = 0;
   while (r->remaining >= 4)
   {
      int mode = qr_take(r, 4);
      int count, width;
      if (!mode)
         break;
      if (mode == 7)
      {
         int eci = qr_take(r, 8);
         if (eci < 0 || eci >= 224)
            return -1;
         if (eci >= 128 && qr_take(r, eci < 192 ? 8 : 16) < 0)
            return -1;
         continue;
      }
      switch (mode)
      {
         case 1: width = 10 + 2*group; break;
         case 2: width = 9 + 2*group; break;
         case 4: width = version < 10 ? 8 : 16; break;
         case 8: width = 8 + 2*group; break;
         default: return -1;
      }
      count = qr_take(r, width);
      if (count < 0)
         return -1;
      while (count > 0)
      {
         int n = 1, value;
         /* Never write over the byte the reader is consuming. */
         if (out + used + 3 > r->words + r->pos)
            return -1;
         if (mode == 4)
         {
            value = qr_take(r, 8);
            if (value < 0)
               return -1;
            out[used++] = (uint8_t)value;
         }
         else if (mode == 8)
         {
            value = qr_take(r, 13);
            if (value < 0)
               return -1;
            value = (value/192)*256 + value%192;
            value += value < 0x1f00 ? 0x8140 : 0xc140;
            out[used++] = (uint8_t)(value >> 8);
            out[used++] = (uint8_t)value;
         }
         else if (mode == 2)
         {
            n = count >= 2 ? 2 : 1;
            value = qr_take(r, n == 2 ? 11 : 6);
            if (value < 0 || value >= (n == 2 ? 2025 : 45))
               return -1;
            if (n == 2)
               out[used++] = alphabet[value/45];
            out[used++] = alphabet[value%45];
         }
         else
         {
            int j;
            n = count >= 3 ? 3 : count;
            value = qr_take(r, n*3+1);
            if (value < 0)
               return -1;
            for (j = n-1; j >= 0; j--)
            {
               out[used+j] = (uint8_t)('0' + value%10);
               value /= 10;
            }
            if (value)
               return -1;
            used += n;
         }
         count -= n;
      }
   }
   out[used] = 0;
   return used;
}

static unsigned rqr_side(const rqr_grid_t *grid)
{
   unsigned n = grid ? grid->bytes[0] : 0;
   return n >= 21 && n <= 177 && (n - 17) % 4 == 0 ? n : 0;
}

bool rqr_decode_source(const struct rqr_source *grid, int n, rqr_result_t *result)
{
   struct qr_layout q;
   struct qr_reader reader;
   uint8_t *words;
   int b, format, length, version;
   if (!result)
      return false;
   result->length = 0;
   if (!n)
      return false;
   format = qr_read_format(grid, n);
   if (format < 0)
      return false;

   /* Correct blocks at the far end of the lent destination. The reader
    * skips parity in place as the decoded payload grows from the front. */
   version = (n-17)/4;
   reader.remaining = 8 * qr_layout_init(&q, version, format/8);
   words = result->bytes + sizeof(result->bytes) - q.words;
   qr_walk(&q, grid, NULL, words, format%8);
   for (b = 0; b < q.blocks; b++)
      if (!qr_correct(words + qr_start(&q, b),
               q.stride + (b >= q.short_count), q.parity))
         return false;
   reader.layout = &q;
   reader.words  = words;
   reader.pos    = 0;
   reader.block  = 0;
   reader.end    = qr_start(&q, 1) - q.parity;
   reader.shift  = 7;
   length = qr_unpack(&reader, version, result->bytes);
   if (length < 0)
      return false;
   result->length = length;
   return true;
}

static int qr_grid_read(const void *ctx, int pos)
{
   return qr_get((const rqr_grid_t*)ctx, pos);
}

bool rqr_decode(const rqr_grid_t *grid, rqr_result_t *result)
{
   struct rqr_source source;
   source.ctx  = grid;
   source.read = qr_grid_read;
   return rqr_decode_source(&source, rqr_side(grid), result);
}

unsigned rqr_draw(const rqr_grid_t *grid, unsigned limit,
      rqr_rect_t rect, void *ctx)
{
   unsigned n     = rqr_side(grid);
   unsigned scale = limit / (n + 8);
   unsigned side  = scale * (n + 8);
   unsigned y;
   if (!rect || !n || !scale)
      return 0;
   rect(ctx, 0, 0, side, side, false);
   for (y = 0; y < n; y++)
   {
      unsigned x, start = 0;
      for (x = 0; x <= n; x++)
      {
         if (x < n && qr_get(grid, y * n + x))
            continue;
         if (x > start)
            rect(ctx, (start + 4) * scale, (y + 4) * scale,
                  (x - start) * scale, scale, true);
         start = x + 1;
      }
   }
   return side;
}
