/* SPDX-License-Identifier: MIT */
/* A priming packet, an unrelated track and a packet trimmed at both
 * ends. Only the retained 48 stereo frames should be converted. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/rmp4.h>
#include <formats/rmp4_audio.h>
#include <formats/raac.h>

#define CHECK(x) do { if (!(x)) { \
   fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct rmp4 { unsigned reads; };
struct raac { unsigned packets, copies; };
static struct rmp4 movie;
static struct raac decoder;
static rmp4_track track;
static const uint8_t headers[] = {0x11, 0x90};
static const uint8_t samples[] = {1, 2, 3, 4};

rmp4_t *rmp4_open_memory_avail(const uint8_t *data, size_t size,
      size_t avail, int *more, size_t *lo, size_t *hi)
{
   (void)more; (void)lo; (void)hi;
   CHECK(data == samples && size == sizeof(samples) && avail == size);
   movie.reads = 0;
   track.type = RMP4_TRACK_AUDIO;
   track.codec = RMP4_CODEC_AAC;
   track.media_skip = 1024 + 17;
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

raac_t *raac_open(const uint8_t *asc, size_t size)
{
   CHECK(asc == headers && size == sizeof(headers));
   decoder.packets = decoder.copies = 0;
   return &decoder;
}

unsigned raac_channels(const raac_t *d) { (void)d; return 2; }
unsigned raac_sample_rate(const raac_t *d) { (void)d; return 48000; }

int raac_decode(raac_t *d, const uint8_t *data, size_t size)
{
   CHECK(size == 1 && data == samples + 2 * d->packets);
   d->packets++;
   return 1024;
}

void raac_copy_f32(const raac_t *d, size_t first, size_t count, float *out)
{
   CHECK(d->packets == 2 && first == 17 && count == 48);
   decoder.copies++;
   while (count--)
      out[2 * count] = out[2 * count + 1] = 0.25f;
}

void raac_copy_s16(const raac_t *d, size_t first, size_t count, int16_t *out)
{
   CHECK(d->packets == 2 && first == 17 && count == 48);
   decoder.copies++;
   while (count--)
      out[2 * count] = out[2 * count + 1] = 8192;
}

void raac_close(raac_t *d) { CHECK(d->packets == 2 && d->copies == 1); }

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
   puts("PASS: MP4 AAC priming, edit trim and preview cap");
   return 0;
}
