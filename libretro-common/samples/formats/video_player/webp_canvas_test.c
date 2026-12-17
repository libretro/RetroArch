/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/image.h>
#include <formats/rwebp.h>
#include <formats/video_player.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <rthreads/rthreads.h>
#include <time/rtime.h>

/* Trace full 4x4 heap-to-heap canvas copies in the decoder. Stack table
 * copies and row-sized codec work are not transport copies. */
static void *canvas_allocations[128];
static unsigned canvas_live, canvas_copies;
static int canvas_trace;
static void *canvas_malloc(size_t size)
{
   void *p = malloc(size);
   if (canvas_trace && p && size == 16 * sizeof(uint32_t))
   {
      if (canvas_live >= 128) abort();
      canvas_allocations[canvas_live++] = p;
   }
   return p;
}
static void canvas_free(void *p)
{
   unsigned i;
   for (i = 0; i < canvas_live; i++)
      if (canvas_allocations[i] == p)
      {
         canvas_allocations[i] = canvas_allocations[--canvas_live];
         break;
      }
   free(p);
}
static void *canvas_memcpy(void *dst, const void *src, size_t size)
{
   unsigned i, from = 0, to = 0;
   if (size == 16 * sizeof(uint32_t))
      for (i = 0; i < canvas_live; i++)
      {
         if (canvas_allocations[i] == src) from = 1;
         if (canvas_allocations[i] == dst) to = 1;
      }
   if (from && to) canvas_copies++;
   return memcpy(dst, src, size);
}
#define malloc canvas_malloc
#define free canvas_free
#define memcpy canvas_memcpy
#include "../../../formats/webp/rwebp.c"
#undef malloc
#undef free
#undef memcpy

static const unsigned char anim_webp[] = {
   0x52, 0x49, 0x46, 0x46, 0xb4, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50,
   0x56, 0x50, 0x38, 0x58, 0x0a, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   0x03, 0x00, 0x00, 0x03, 0x00, 0x00, 0x41, 0x4e, 0x49, 0x4d, 0x06, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4e, 0x4d, 0x46,
   0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00,
   0x00, 0x03, 0x00, 0x00, 0x32, 0x00, 0x00, 0x02, 0x56, 0x50, 0x38, 0x4c,
   0x0f, 0x00, 0x00, 0x00, 0x2f, 0x03, 0xc0, 0x00, 0x00, 0x07, 0x10, 0xfd,
   0x8f, 0xfe, 0x07, 0x22, 0xa2, 0xff, 0x01, 0x00, 0x41, 0x4e, 0x4d, 0x46,
   0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00,
   0x00, 0x03, 0x00, 0x00, 0x32, 0x00, 0x00, 0x00, 0x56, 0x50, 0x38, 0x4c,
   0x0f, 0x00, 0x00, 0x00, 0x2f, 0x03, 0xc0, 0x00, 0x00, 0x07, 0x10, 0xd1,
   0xff, 0xfe, 0x07, 0x22, 0xa2, 0xff, 0x01, 0x00, 0x41, 0x4e, 0x4d, 0x46,
   0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00,
   0x00, 0x03, 0x00, 0x00, 0x32, 0x00, 0x00, 0x00, 0x56, 0x50, 0x38, 0x4c,
   0x0f, 0x00, 0x00, 0x00, 0x2f, 0x03, 0xc0, 0x00, 0x00, 0x07, 0xd0, 0xff,
   0x88, 0xfe, 0x07, 0x22, 0xa2, 0xff, 0x01, 0x00
};
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* Odd-sized unused chunk between frames one and two. Only the two
 * ANMF headers and the intervening RIFF header may be requested. */
struct webp_window
{
   uint8_t bytes[sizeof(anim_webp) + 266];
   uint8_t visible[sizeof(anim_webp) + 266];
   unsigned reads;
};

static bool window_read(void *user, size_t lo, size_t hi)
{
   struct webp_window *w = (struct webp_window*)user;
   CHECK(hi == lo + 8 && (lo == 44 || lo == 92 || lo == 358));
   memcpy(w->visible + lo, w->bytes + lo, hi - lo);
   w->reads++;
   return true;
}

static void sparse_headers(void)
{
   struct webp_window w;
   rwebp_anim_stream_t *stream, *ref;
   int pass, frame;
   memset(&w, 0, sizeof(w));
   memcpy(w.bytes, anim_webp, 92);
   w.bytes[4] = (uint8_t)(sizeof(w.bytes) - 8);
   w.bytes[5] = (uint8_t)((sizeof(w.bytes) - 8) >> 8);
   memcpy(w.bytes + 92, "JUNK", 4);
   w.bytes[96] = w.bytes[97] = 1;
   memcpy(w.bytes + 358, anim_webp + 92, sizeof(anim_webp) - 92);
   memcpy(w.visible, w.bytes, 44);
   stream = rwebp_anim_stream_open_window(w.visible, sizeof(w.bytes), 44,
         window_read, &w);
   ref = rwebp_anim_stream_open(anim_webp, sizeof(anim_webp));
   CHECK(stream && ref && w.reads == 3);
   for (pass = 0; pass < 2; pass++)
   {
      for (frame = 0; frame < 3; frame++)
      {
         int da, db;
         const uint32_t *a, *b;
         size_t off = frame ? 358 + (frame - 1) * 48 : 44;
         CHECK(rwebp_anim_stream_consumed(stream) == off);
         memset(w.visible, 0xa5, sizeof(w.visible));
         memcpy(w.visible + off, w.bytes + off, 48);
         rwebp_anim_stream_set_avail(stream, off + 48);
         a = rwebp_anim_stream_next(stream, &da);
         b = rwebp_anim_stream_next(ref, &db);
         CHECK(a && b && da == db && !memcmp(a, b, 16 * sizeof(*a)));
      }
      rwebp_anim_stream_rewind(stream);
      rwebp_anim_stream_rewind(ref);
   }
   rwebp_anim_stream_close(stream);
   rwebp_anim_stream_close(ref);
}

static void independent(unsigned char *blob)
{
   size_t p;
   for (p = 12; p + 8 <= sizeof(anim_webp);)
   {
      size_t n = blob[p+4] | ((size_t)blob[p+5] << 8)
            | ((size_t)blob[p+6] << 16) | ((size_t)blob[p+7] << 24);
      if (!memcmp(blob + p, "ANMF", 4)) blob[p + 8 + 15] |= 2;
      p += 8 + n + (n & 1);
   }
}

static void eager_canvases(int separate, int dispose, int broken)
{
   unsigned char blob[sizeof(anim_webp)];
   uint32_t reference[3][16];
   rwebp_anim_stream_t *stream;
   rwebp_anim_t *eager;
   const uint32_t *pixels;
   size_t pos;
   int i, duration;
   canvas_trace = 1;
   memcpy(blob, anim_webp, sizeof(blob));
   if (separate) independent(blob);
   if (dispose)
      for (pos = 12; pos + 8 <= sizeof(blob);)
      {
         size_t n = blob[pos+4] | ((size_t)blob[pos+5] << 8)
               | ((size_t)blob[pos+6] << 16) | ((size_t)blob[pos+7] << 24);
         if (!memcmp(blob + pos, "ANMF", 4)) blob[pos + 8 + 15] |= 1;
         pos += 8 + n + (n & 1);
      }
   stream = rwebp_anim_stream_open(blob, sizeof(blob)); CHECK(stream);
   for (i = 0; i < 3; i++)
   {
      pixels = rwebp_anim_stream_next(stream, &duration);
      CHECK(pixels && duration == 50);
      memcpy(reference[i], pixels, sizeof(reference[i]));
   }
   CHECK(!rwebp_anim_stream_next(stream, &duration));
   rwebp_anim_stream_close(stream);
   CHECK(canvas_live == 0);
   if (broken)
      blob[sizeof(blob) - 16] = 0; /* Last VP8L signature: keep two frames. */
   canvas_copies = 0;
   eager = rwebp_anim_decode(blob, sizeof(blob));
   CHECK(eager && eager->num_frames == (broken ? 2 : 3) && eager->canvas_w == 4
         && eager->canvas_h == 4);
   CHECK(canvas_copies == (unsigned)(separate || dispose ? 0 : 2));
   /* All retained frames must survive later decoding and stream close. */
   for (i = 0; i < eager->num_frames; i++)
   {
      CHECK(eager->frames[i].duration == 50);
      CHECK(!memcmp(eager->frames[i].pixels, reference[i], sizeof(reference[i])));
      if (i) CHECK(eager->frames[i].pixels != eager->frames[i - 1].pixels);
   }
   rwebp_anim_free(eager);
   CHECK(canvas_live == 0);
   canvas_trace = 0;
}

static void decoder_lease(void)
{
   unsigned char blob[sizeof(anim_webp)];
   uint32_t saved[16];
   const uint32_t *pixels;
   void *owner;
   rwebp_anim_stream_t *s;
   int duration;
   memcpy(blob, anim_webp, sizeof(blob));
   independent(blob);
   s = rwebp_anim_stream_open(blob, sizeof(blob));
   CHECK(s && !rwebp_anim_stream_take_pixels(s));
   pixels = rwebp_anim_stream_next(s, &duration);
   CHECK(pixels && duration == 50);
   memcpy(saved, pixels, sizeof(saved));
   owner = rwebp_anim_stream_take_pixels(s);
   CHECK(owner == pixels && !rwebp_anim_stream_take_pixels(s));
   CHECK(rwebp_anim_stream_next(s, &duration));
   rwebp_anim_stream_set_argb(s, 1);
   rwebp_anim_stream_rewind(s);
   CHECK(rwebp_anim_stream_next(s, &duration));
   rwebp_anim_stream_close(s);
   CHECK(!memcmp(saved, owner, sizeof(saved)));
   free(owner);
   s = rwebp_anim_stream_open(anim_webp, sizeof(anim_webp));
   CHECK(s && rwebp_anim_stream_next(s, &duration));
   CHECK(!rwebp_anim_stream_take_pixels(s));
   rwebp_anim_stream_close(s);
}

#ifdef HAVE_THREADS
struct sink_state
{
   uint32_t slots[2][16], saved[2][16];
   const uint32_t *held[2];
   unsigned shown;
   retro_atomic_int_t copies;
   int borrow, accept;
};
static int start(void *user, unsigned w, unsigned h, unsigned slots)
{
   struct sink_state *k = (struct sink_state*)user;
   CHECK(w == 4 && h == 4 && slots == 2);
   return VIDEO_PLAYER_RGBA | (k->accept ? VIDEO_PLAYER_BORROW_PIXELS : 0);
}
static uint32_t *begin(void *user, unsigned slot)
{ CHECK(slot < 2); return ((struct sink_state*)user)->slots[slot]; }
static enum video_player_present present(void *user, const video_player_frame_t *fr)
{
   struct sink_state *k = (struct sink_state*)user;
   unsigned slot = fr->slot;
   CHECK(slot < 2 && !k->held[slot]);
   CHECK(k->borrow ? fr->pixels != NULL : fr->pixels == NULL);
   CHECK(!fr->planar && !fr->hw);
   k->held[slot] = fr->pixels ? fr->pixels : k->slots[slot];
   memcpy(k->saved[slot], k->held[slot], sizeof(k->saved[slot]));
   k->shown++;
   return VIDEO_PLAYER_PRESENT_QUEUED;
}
static void decoded(void *user, enum video_player_how how)
{
   if (how == VIDEO_PLAYER_COPY || how == VIDEO_PLAYER_SWIZZLE)
      retro_atomic_fetch_add_int(&((struct sink_state*)user)->copies, 1);
}
static void worker_lease(int borrow, int separate)
{
   unsigned char blob[sizeof(anim_webp)];
   struct sink_state k;
   video_player_sink_t sink;
   video_player_t *p;
   rwebp_anim_stream_t *s;
   unsigned i, j;
   memset(&k, 0, sizeof(k)); memset(&sink, 0, sizeof(sink));
   memset(k.slots, 0x55, sizeof(k.slots)); k.accept = borrow; k.borrow = borrow && separate;
   memcpy(blob, anim_webp, sizeof(blob));
   if (separate) independent(blob);
   s = rwebp_anim_stream_open(blob, sizeof(blob)); CHECK(s);
   sink.user = &k; sink.start = start; sink.slot_begin = begin;
   sink.present = present; sink.decoded = decoded;
   p = video_player_new(s, IMAGE_TYPE_WEBP, 1, &sink, 0); CHECK(p);
   for (i = 0; i < 2000 && k.shown < 2; i++)
   {
      CHECK(video_player_poll(p, (int64_t)i * 10000) == VIDEO_PLAYER_PLAYING);
      retro_sleep(1);
   }
   CHECK(k.shown == 2 && k.held[0] && k.held[1]);
   CHECK(k.borrow ? retro_atomic_load_acquire_int(&k.copies) == 0
                : retro_atomic_load_acquire_int(&k.copies) >= 2);
   for (i = 0; i < 2; i++)
   {
      CHECK(!memcmp(k.held[i], k.saved[i], sizeof(k.saved[i])));
      if (k.borrow)
         for (j = 0; j < 16; j++) CHECK(k.slots[i][j] == 0x55555555u);
   }
   if (k.borrow) CHECK(!video_player_stop(p));
   video_player_slot_released(p, 0); video_player_slot_released(p, 1);
   for (i = 0; i < 2000 && !video_player_stop(p); i++) retro_sleep(1);
   CHECK(i < 2000);
   video_player_free(p); rwebp_anim_stream_close(s);
   video_player_worker_deinit();
}
#endif
static void alpha_borrows(void)
{
   static const uint8_t raw[] = {0, 7, 42};
   uint32_t out[33] = {0x112233, 0x445566}, words[8], scratch[5];
   uint8_t ring[8], row[33];
   alph_st a;
   vlbd *lb;
   unsigned bits, x;

   CHECK(alph_begin(&a, raw, sizeof(raw), 2, 1));
   CHECK(!a.lines && a.raw == raw + 1);
   alph_row(&a, 0, out);
   CHECK(out[0] == 0x07112233 && out[1] == 0x2a445566);
   alph_end(&a);

   lb = (vlbd*)calloc(1, sizeof(*lb));
   CHECK(lb);
   for (x = 0; x < 8; x++) ring[x] = (uint8_t)(x * 31);
   lb->st.pix8 = ring;
   lb->st.ring_mask = 7;
   lb->st.pi = 10;
   lb->cw = 5;
   a.lb = lb;
   for (x = 0; x < 256; x++) a.lut[x] = (uint8_t)(255 - x);
   for (bits = 0; bits <= 3; bits++)
   {
      unsigned per = 8 >> bits;
      a.bits = bits;
      a.w = (4u << bits) + 1;
      alph_stream_row(&a, 1, row, NULL);
      a.next = 1;
      a.h = 2;
      for (x = 0; x < a.w; x++) out[x] = 0xff123456u;
      alph_row(&a, 1, out);
      CHECK(a.next == 2 && !a.lines);
      for (x = 0; x < a.w; x++)
      {
         unsigned v = ring[(5 + (x >> bits)) & 7];
         CHECK(out[x] == (0x123456u | ((uint32_t)row[x] << 24)));
         CHECK(row[x] == 255 - ((v >> ((x * per) % 8)) & ((1u << per) - 1)));
      }
   }
   /* The word decoder also wraps, and only its green byte is alpha. */
   lb->st.pix8 = NULL;
   lb->st.pix = words;
   lb->srow = scratch;
   lb->width = a.w = 5;
   a.next = 1;
   for (x = 0; x < 8; x++) words[x] = 0xffab00cdu | (x << 8);
   alph_row(&a, 1, out);
   for (x = 0; x < a.w; x++)
      CHECK(out[x] == (0x123456u | (((5u + x) & 7u) << 24)));
   free(lb);
}

int main(void)
{
   sparse_headers();
   alpha_borrows();
   eager_canvases(0, 0, 0); eager_canvases(1, 0, 0);
   eager_canvases(0, 1, 0); eager_canvases(1, 0, 1);
   decoder_lease();
#ifdef HAVE_THREADS
   worker_lease(1, 1); worker_lease(0, 1); worker_lease(1, 0);
#endif
   puts("PASS: WebP canvas ownership, two worker slots and copy fallback");
   return 0;
}
