/* SPDX-License-Identifier: MIT */
/* Test the MP4 preview adapter with a counting demuxer and decoder.
 * A one-millisecond preview ends partway through the second audio
 * packet. Neither a copied packet nor a read of the tail is needed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/rmp4.h>
#include <formats/rmp4_audio.h>
#include <formats/rvorbis.h>

#define CHECK(x) do { if (!(x)) { \
   fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct rmp4 { unsigned reads; };
struct rvorbis { unsigned packets; int s16; };
static struct rmp4 movie;
static struct rvorbis decoder;
static rmp4_track track;
static const uint8_t headers[37] = {2, 30, 2};
static const uint8_t samples[] = {1, 2, 3, 4};

rmp4_t *rmp4_open_memory_avail(const uint8_t *data, size_t size,
      size_t avail, int *more, size_t *lo, size_t *hi)
{
   (void)more; (void)lo; (void)hi;
   CHECK(data == samples && size == sizeof(samples) && avail == size);
   movie.reads = 0;
   track.type = RMP4_TRACK_AUDIO;
   track.codec = RMP4_CODEC_VORBIS;
   track.sample_rate = 48000;
   track.codec_private = headers;
   track.codec_private_size = sizeof(headers);
   return &movie;
}

int rmp4_num_tracks(const rmp4_t *m) { (void)m; return 2; }
const rmp4_track *rmp4_get_track(const rmp4_t *m, int index)
{
   (void)m;
   return index == 1 ? &track : NULL;
}
void rmp4_close(rmp4_t *m) { CHECK(m->reads == 3); }

int rmp4_read_packet(rmp4_t *m, rmp4_packet *pkt)
{
   CHECK(m->reads < 3);
   pkt->track = m->reads != 1;
   pkt->size = 1;
   pkt->data = samples + m->reads++;
   return 1;
}

rvorbis *rvorbis_open_packets(const unsigned char *id, int id_len,
      const unsigned char *setup, int setup_len, int *error, rvorbis_alloc *alloc)
{
   (void)error; (void)alloc;
   CHECK(id == headers + 3 && id_len == 30);
   CHECK(setup == headers + 35 && setup_len == 2);
   decoder.packets = 0;
   return &decoder;
}

rvorbis_info rvorbis_get_info(rvorbis *v)
{
   rvorbis_info info;
   (void)v;
   memset(&info, 0, sizeof(info));
   info.channels = 2;
   info.sample_rate = 48000;
   return info;
}

int rvorbis_packet_decode(rvorbis *v, const void *packet, size_t len, int s16)
{
   CHECK(len == 1 && packet == samples + 2 * v->packets);
   v->s16 = s16;
   return v->packets++ ? 128 : 0;
}

int rvorbis_packet_read_float(rvorbis *v, int ch, float *out, int count)
{
   CHECK(!v->s16 && ch == 2 && count == 96);
   while (count) out[--count] = 0.25f;
   return 48;
}

int rvorbis_packet_read_s16(rvorbis *v, int ch, int16_t *out, int count)
{
   CHECK(v->s16 && ch == 2 && count == 96);
   while (count) out[--count] = 8192;
   return 48;
}
void rvorbis_close(rvorbis *v) { CHECK(v->packets == 2); }

int main(void)
{
   int16_t *pcm;
   float *fp;
   size_t frames;
   unsigned rate, ch;
   CHECK(rmp4_audio_decode(samples, sizeof(samples), 1, &pcm, &frames, &rate, &ch));
   CHECK(rate == 48000 && ch == 2 && frames == 48 && pcm[95] == 8192);
   free(pcm);
   CHECK(rmp4_audio_decode_f32(samples, sizeof(samples), 1, &fp, &frames, &rate, &ch));
   CHECK(rate == 48000 && ch == 2 && frames == 48 && fp[95] == 0.25f);
   free(fp);
   puts("PASS: MP4 Vorbis header and packet borrows, overlap and preview cap");
   return 0;
}
