/* raac_adts_parse and raac_set_channel_order: ADTS headers read into
 * the AudioSpecificConfig raac_open takes, and the layouts that have a
 * WAVE channel order and those that don't. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/raac.h>

static int fails;
static float stream_pcm[2048], wave_pcm[2048];
static int16_t stream_s16[2048], wave_s16[2048];
static const uint8_t crc_headers[3][15] = {
   {0xff,0xf0,0x4c,0x80,0x25,0x9f,0xfd,0x00,0x18,0xb6,0xbf},
   {0xff,0xf0,0x4c,0x80,0x25,0x9f,0xfe,0x00,0x18,0x00,0x30,0xb7,0xa0},
   {0xff,0xf0,0x4c,0x80,0x25,0x9f,0xff,0x00,0x18,0x00,0x30,0x00,0x48,0x31,0x69}
};

#define CHECK(cond, what) \
   do { if (!(cond)) { printf("FAIL: %s\n", what); fails++; } } while (0)

typedef struct
{
   uint8_t buf[32];
   size_t  pos;
} bw_t;

static void put(bw_t *w, unsigned v, int n)
{
   while (n--)
   {
      if ((v >> n) & 1)
         w->buf[w->pos >> 3] |= (uint8_t)(0x80 >> (w->pos & 7));
      w->pos++;
   }
}

/* An ADTS header: LC at 48 kHz, chcfg channels, frame of len bytes,
 * CRC present when crc. */
static void adts_header(uint8_t *h, unsigned chcfg, unsigned len, int crc)
{
   h[0] = 0xFF;
   h[1] = (uint8_t)(0xF0 | (crc ? 0 : 1));
   h[2] = (uint8_t)((1u << 6) | (3u << 2) | (chcfg >> 2));
   h[3] = (uint8_t)(((chcfg & 3) << 6) | ((len >> 11) & 3));
   h[4] = (uint8_t)(len >> 3);
   h[5] = (uint8_t)(((len & 7) << 5) | 0x1F);
   h[6] = 0xFC;
}

/* An ASC or raw-data-block PCE, LC at 48 kHz, carrying @nfront
 * front elements (SCE unless the bit in @front_cpe is set) and one
 * LFE when @lfe. */
static size_t pce_config(uint8_t *out, unsigned nfront, unsigned front_cpe,
      int lfe, int raw)
{
   bw_t     w;
   unsigned i;
   memset(&w, 0, sizeof(w));
   if (raw) put(&w, 5, 3); /* ID_PCE */
   else
   {
      put(&w, 2, 5);        /* AAC LC */
      put(&w, 3, 4);        /* 48 kHz */
      put(&w, 0, 4);        /* channelConfiguration 0: PCE follows */
      put(&w, 0, 3);        /* frameLength, dependsOnCore, extension */
   }
   put(&w, 0, 4);        /* element_instance_tag */
   put(&w, 1, 2);        /* object_type */
   put(&w, 3, 4);        /* sampling_frequency_index */
   put(&w, nfront, 4);
   put(&w, 0, 4);        /* side */
   put(&w, 0, 4);        /* back */
   put(&w, lfe ? 1 : 0, 2);
   put(&w, 0, 3);        /* assoc data */
   put(&w, 0, 4);        /* cc */
   put(&w, 0, 3);        /* no mixdowns */
   for (i = 0; i < nfront; i++)
   {
      put(&w, (front_cpe >> i) & 1, 1);
      put(&w, i, 4);
   }
   if (lfe)
      put(&w, 0, 4);
   w.pos = (w.pos + 7) & ~(size_t)7;
   put(&w, 0, 8);        /* comment_field_bytes */
   if (raw) put(&w, 7, 3); /* END */
   memcpy(out, w.buf, (w.pos + 7) >> 3);
   return (w.pos + 7) >> 3;
}

static size_t pce_asc(uint8_t *out, unsigned nfront, unsigned front_cpe, int lfe)
{
   return pce_config(out, nfront, front_cpe, lfe, 0);
}

/* Front/back mono elements with different PNS gains and selectable order. */
static size_t dual_sce(uint8_t *out, int reverse)
{
   bw_t w;
   unsigned i;
   memset(&w, 0, sizeof(w));
   put(&w, 5, 3);
   put(&w, 0, 4);
   put(&w, 1, 2);
   put(&w, 3, 4);
   put(&w, 1, 4); /* front SCE 0 */
   put(&w, 0, 4);
   put(&w, 1, 4); /* back SCE 1 */
   put(&w, 0, 2);
   put(&w, 0, 3);
   put(&w, 0, 4);
   put(&w, 0, 3);
   put(&w, 0, 5);
   put(&w, 1, 5);
   w.pos = (w.pos + 7) & ~(size_t)7;
   put(&w, 0, 8);
   for (i = 0; i < 2; i++)
   {
      unsigned tag = reverse ? 1 - i : i;
      put(&w, 0, 3);
      put(&w, tag, 4);
      put(&w, 140 + 20 * tag, 8);
      put(&w, 0, 4); /* reserved, long window, sine */
      put(&w, 1, 6);
      put(&w, 0, 1);
      put(&w, 13, 4); /* one PNS scalefactor band */
      put(&w, 1, 5);
      put(&w, 256, 9);
      put(&w, 0, 3);
   }
   put(&w, 7, 3);
   memcpy(out, w.buf, (w.pos + 7) / 8);
   return (w.pos + 7) / 8;
}

int main(void)
{
   uint8_t     h[16];
   uint8_t     asc[32];
   uint8_t     frame[128];
   size_t      n, cut;
   raac_adts_t a;
   raac_t     *dec;
   void       *state;
   size_t      state_size;
   unsigned    cfg, blocks, bit;

   /* headers */
   adts_header(h, 2, 300, 0);
   CHECK(raac_adts_parse(h, 7, &a) == 0, "adts parse");
   CHECK(a.frame_size == 300 && a.header_size == 7 && a.raw_blocks == 1,
         "adts fields");
   CHECK(a.asc[0] == 0x11 && a.asc[1] == 0x90, "adts asc (LC 48k stereo)");
   CHECK(raac_adts_header_crc(h, 7) == 0, "unprotected header is not CRC-verified");
   for (blocks = 2; blocks <= 4; blocks++)
   {
      size_t header_size = 7 + 2 * blocks;
      const uint8_t *vector = crc_headers[blocks - 2];
      CHECK(raac_adts_header_crc(vector, header_size) == 1, "known ADTS header CRC");
      for (cut = 0; cut < header_size; cut++)
         CHECK(raac_adts_header_crc(vector, cut) < 0, "truncated CRC header");
      for (bit = 0; bit < header_size * 8; bit++)
      {
         memcpy(h, vector, header_size);
         h[bit >> 3] ^= (uint8_t)(1u << (bit & 7));
         CHECK(raac_adts_header_crc(h, header_size) != 1,
               "header or check-word bit flip cannot remain verified");
      }
      dec = raac_open_adts(vector, header_size);
      CHECK(dec != NULL, "verified ADTS header opens without payload");
      raac_close(dec);
      CHECK(raac_open_adts(vector, 7) == NULL, "protected multi-block open needs CRC");
      memcpy(h, vector, header_size);
      h[header_size - 1] ^= 1;
      CHECK(raac_open_adts(h, header_size) == NULL, "open rejects bad header CRC");
      memcpy(h, vector, header_size);
      h[header_size] = 0xa5;
      CHECK(raac_adts_header_crc(h, header_size + 1) == 1,
            "header check does not claim payload verification");
   }
   for (blocks = 1; blocks <= 4; blocks++)
   {
      adts_header(h, 2, 300, 1);
      h[6] |= (uint8_t)(blocks - 1);
      CHECK(raac_adts_parse(h, 7, &a) == 0 && a.raw_blocks == blocks
            && a.header_size == 7 + 2 * blocks, "protected ADTS block positions");
      adts_header(h, 2, 7 + blocks - 1, 0);
      h[6] |= (uint8_t)(blocks - 1);
      CHECK(raac_adts_parse(h, 7, &a) < 0, "ADTS missing raw block bytes");
      adts_header(h, 2, 7 + 5 * blocks - 1, 1);
      h[6] |= (uint8_t)(blocks - 1);
      if (blocks > 1)
         CHECK(raac_adts_parse(h, 7, &a) < 0, "ADTS missing block CRC bytes");
   }
   adts_header(h, 6, 1000, 1);
   CHECK(raac_adts_parse(h, 9, &a) == 0 && a.header_size == 9
         && a.frame_size == 1000, "adts with CRC");
   CHECK(raac_adts_header_crc(h, 7) == 0, "single-block combined CRC not verified");
   CHECK(raac_adts_parse(h, 6, &a) < 0, "adts too short");
   h[0] = 0xFE;
   CHECK(raac_adts_parse(h, 9, &a) < 0, "adts without sync");
   adts_header(h, 2, 7, 0);
   CHECK(raac_adts_parse(h, 7, &a) < 0, "adts frame no longer than header");

   /* every standard configuration has a WAVE order */
   for (cfg = 1; cfg <= 7; cfg++)
   {
      char what[64];
      adts_header(h, cfg, 300, 0);
      raac_adts_parse(h, 7, &a);
      dec = raac_open(a.asc, sizeof(a.asc));
      sprintf(what, "open channelConfiguration %u", cfg);
      CHECK(dec != NULL, what);
      sprintf(what, "WAVE order, channelConfiguration %u", cfg);
      CHECK(raac_set_channel_order(dec, RAAC_ORDER_WAVE) == 0, what);
      CHECK(raac_set_channel_order(dec, RAAC_ORDER_STREAM) == 0,
            "back to stream order");
      state_size = raac_state_size(dec);
      state = malloc(state_size);
      CHECK(state != NULL, "standard layout state allocation");
      if (state)
      {
         raac_save_state(dec, state);
         raac_reset(dec);
         CHECK(raac_load_state(dec, state, state_size) == 0,
               "restore standard layout after reset");
         free(state);
      }
      raac_close(dec);
      dec = raac_open_adts(h, 7);
      CHECK(dec != NULL, "ADTS standard configuration from header alone");
      raac_close(dec);
   }

   /* a PCE of C, L/R, LFE maps; one with two front SCEs doesn't */
   n   = pce_asc(asc, 2, 2, 1);
   dec = raac_open(asc, n);
   CHECK(dec && raac_channels(dec) == 4, "open PCE C L R LFE");
   CHECK(raac_set_channel_order(dec, RAAC_ORDER_WAVE) == 0,
         "WAVE order for PCE C L R LFE");
   raac_close(dec);
   n   = pce_asc(asc, 2, 0, 0);
   dec = raac_open(asc, n);
   CHECK(dec && raac_channels(dec) == 2, "open PCE C C");
   CHECK(raac_set_channel_order(dec, RAAC_ORDER_WAVE) < 0,
         "no WAVE order for two front centres");
   raac_close(dec);

   memset(frame, 0, sizeof(frame));
   n = pce_config(frame + 7, 2, 2, 1, 1);
   adts_header(frame, 0, (unsigned)n + 7, 0);
   dec = raac_open_adts(frame, n + 7);
   CHECK(dec && raac_channels(dec) == 4, "ADTS in-band PCE C L R LFE");
   CHECK(raac_set_channel_order(dec, RAAC_ORDER_WAVE) == 0, "ADTS PCE WAVE map");
   state_size = raac_state_size(dec);
   state = malloc(state_size);
   CHECK(state != NULL, "PCE state allocation");
   if (state) raac_save_state(dec, state);
   raac_close(dec);
   n = pce_config(frame + 7, 2, 1, 1, 1);
   adts_header(frame, 0, (unsigned)n + 7, 0);
   dec = raac_open_adts(frame, n + 7);
   CHECK(dec != NULL, "alternate PCE tag ordering");
   if (state) CHECK(raac_load_state(dec, state, state_size) < 0,
         "PCE state rejects a different tag-to-history mapping");
   free(state);
   raac_close(dec);
   n = pce_config(frame + 7, 2, 2, 1, 1);
   adts_header(frame, 0, (unsigned)n + 7, 0);
   for (cut = 0; cut < n + 6; cut++)
   {
      dec = raac_open_adts(frame, cut);
      CHECK(dec == NULL, "ADTS truncated PCE prefix");
      raac_close(dec);
   }
   dec = raac_open_adts(frame, n + 6);
   CHECK(dec != NULL, "ADTS configuration prefix without audio or END");
   raac_close(dec);
   frame[7] &= 0xfe;
   frame[8] &= 0x7f;
   CHECK(raac_open_adts(frame, n + 7) == NULL, "ADTS PCE profile mismatch");
   n = pce_config(frame + 7, 2, 0, 0, 1);
   adts_header(frame, 0, (unsigned)n + 7, 0);
   CHECK(raac_open_adts(frame, n + 7) == NULL, "ADTS ambiguous PCE WAVE map");
   n = pce_config(frame + 7, 5, 31, 0, 1);
   adts_header(frame, 0, (unsigned)n + 7, 0);
   CHECK(raac_open_adts(frame, n + 7) == NULL, "ADTS PCE exceeds eight channels");

   n = dual_sce(frame + 7, 1);
   adts_header(frame, 0, (unsigned)n + 7, 0);
   dec = raac_open_adts(frame, n + 7);
   CHECK(dec != NULL, "two distinct PCE mono speakers");
   for (cfg = 0; dec && cfg < 2; cfg++)
   {
      unsigned sample;
      int nonzero = 0;
      int reverse = cfg == 0;
      n = dual_sce(frame + 7, reverse);
      raac_set_channel_order(dec, RAAC_ORDER_STREAM);
      CHECK(raac_decode(dec, frame + 7, n) == 1024, "PCE tag-routed frame");
      raac_copy_f32(dec, 0, 1024, stream_pcm);
      raac_copy_s16(dec, 0, 1024, stream_s16);
      raac_set_channel_order(dec, RAAC_ORDER_WAVE);
      raac_copy_f32(dec, 0, 1024, wave_pcm);
      raac_copy_s16(dec, 0, 1024, wave_s16);
      for (sample = 0; sample < 2048; sample++)
      {
         unsigned mapped = reverse ? sample ^ 1 : sample;
         CHECK(stream_pcm[sample] == wave_pcm[mapped], "PCE float order switch");
         CHECK(stream_s16[sample] == wave_s16[mapped], "PCE s16 order switch");
         if (stream_s16[sample]) nonzero = 1;
      }
      CHECK(nonzero, "PCE ordering fixture has audible samples");
   }
   raac_close(dec);

   printf("raac_layout_test: %s (%d failures)\n", fails ? "FAIL" : "PASS",
         fails);
   return fails ? 1 : 0;
}
