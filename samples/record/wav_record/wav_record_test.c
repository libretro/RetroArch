/* The WAV recorder's files, read back: stereo and the surround layouts,
 * an odd rate, blocks of any size and none, the size limit, a file that
 * is never finished, and a disk that is full. */
#include "../../../record/drivers/record_wav.c"
#include <stdio.h>
#ifdef __linux__
#include <signal.h>
#include <sys/resource.h>
#endif
#include <stdarg.h>
#include <formats/rwav.h>

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }

#define TEST_PATH "wav_r\xc3\xa9" "cord.wav"
#define CHECK(cond) do { if (!(cond)) { \
   printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static uint32_t le32(const uint8_t *p)
{
   return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void *start(unsigned channels, double rate, const char *path)
{
   struct record_params params;
   memset(&params, 0, sizeof(params));
   params.filename   = path;
   params.channels   = channels;
   params.samplerate = rate;
   return record_wav.init(&params);
}

static int16_t sample(size_t i)
{
   return (int16_t)(i * 7919 + 13);
}

static int round_trip(unsigned channels, double rate, unsigned mask)
{
   static const size_t blocks[] = { 1, 0, 800, 37, 2048, 534, 1500 };
   static int16_t pcm[2048 * 8];
   struct record_audio_data aud;
   void *file       = NULL;
   int64_t size     = 0;
   size_t total     = 0, i, n;
   unsigned at      = channels > 2 ? 68 : 44;
   const uint8_t *h;
   rwav_t wav;
   void *rec        = start(channels, rate, TEST_PATH);
   CHECK(rec);
   for (n = 0; n < sizeof(blocks) / sizeof(blocks[0]); n++)
   {
      for (i = 0; i < blocks[n] * channels; i++)
         pcm[i]     = sample(total + i);
      aud.data      = pcm;
      aud.frames    = blocks[n];
      CHECK(record_wav.push_audio(rec, &aud));
      total        += blocks[n] * channels;
   }
   CHECK(record_wav.finalize(rec));
   record_wav.free(rec);

   CHECK(filestream_read_file(TEST_PATH, &file, &size));
   h                = (const uint8_t*)file;
   CHECK((size_t)size == at + total * 2);
   CHECK(!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVEfmt ", 8));
   CHECK(le32(h + 4) == size - 8);
   CHECK(!memcmp(h + at - 8, "data", 4) && le32(h + at - 4) == total * 2);
   CHECK(le32(h + 28) == le32(h + 24) * channels * 2);
   if (channels > 2)
      CHECK(le32(h + 40) == mask);
   memset(&wav, 0, sizeof(wav));
   CHECK(rwav_load(&wav, file, (size_t)size) == RWAV_ITERATE_DONE);
   CHECK(wav.numchannels == channels && wav.bitspersample == 16);
   CHECK(wav.samplerate == (unsigned)(rate + 0.5));
   CHECK(wav.numsamples == total / channels);
   for (i = 0; i < total; i++)
      CHECK(((const int16_t*)wav.samples)[i] == sample(i));
   rwav_free(&wav);
   free(file);
   filestream_delete(TEST_PATH);
   return 0;
}

static int limits(void)
{
   static int16_t pcm[64];
   struct record_audio_data aud;
   void *file        = NULL;
   int64_t size      = 0;
   record_wav_t *wav = (record_wav_t*)start(2, 48000, TEST_PATH);
   CHECK(wav);
   aud.data          = pcm;
   aud.frames        = 32;
   /* Room for ten frames more */
   wav->data_bytes   = RECORD_WAV_MAX_DATA / 4 * 4 - 40;
   CHECK(record_wav.push_audio(wav, &aud));
   CHECK(!record_wav.push_audio(wav, &aud));
   CHECK(record_wav.finalize(wav));
   CHECK(record_wav.ended(wav));
   record_wav.free(wav);
   CHECK(filestream_read_file(TEST_PATH, &file, &size));
   CHECK(size == 44 + 40);
   CHECK(le32((uint8_t*)file + 40) == RECORD_WAV_MAX_DATA / 4 * 4);
   free(file);

   /* Never finished: sizes that a player takes for "to the end" */
   wav               = (record_wav_t*)start(8, 192000, TEST_PATH);
   CHECK(wav);
   record_wav.free(wav);
   CHECK(filestream_read_file(TEST_PATH, &file, &size));
   CHECK(size == 68 && le32((uint8_t*)file + 64) == RECORD_WAV_MAX_DATA);
   free(file);
   filestream_delete(TEST_PATH);

   CHECK(!start(0, 48000, TEST_PATH));
   CHECK(!start(2, 48000, "no_such_directory/x.wav"));
#ifdef __linux__
   if ((wav = (record_wav_t*)start(2, 48000, "/dev/full")))
   {
      record_wav.push_audio(wav, &aud);
      CHECK(!record_wav.finalize(wav));
      record_wav.free(wav);
   }
#endif
   return 0;
}

#ifdef __linux__
/* A file that can grow no further, as on a full disk: what it took is
 * kept and says its own length, and nothing is written after it */
static int full_disk(void)
{
   static int16_t pcm[2 * 4096];
   struct rlimit old, now;
   struct record_audio_data aud;
   size_t i;
   void *file        = NULL;
   int64_t size      = 0;
   unsigned pushes   = 0;
   record_wav_t *wav;
   signal(SIGXFSZ, SIG_IGN);
   CHECK(!getrlimit(RLIMIT_FSIZE, &old));
   now               = old;
   for (i = 0; i < 2 * 4096; i++)
      pcm[i]         = sample(i);
   aud.data          = pcm;
   aud.frames        = 4096;

   filestream_delete(TEST_PATH);
   now.rlim_cur      = 40002; /* not a whole frame */
   setrlimit(RLIMIT_FSIZE, &now);
   CHECK((wav = (record_wav_t*)start(2, 48000, TEST_PATH)));
   CHECK(!record_wav.ended(wav));
   while (record_wav.push_audio(wav, &aud) && pushes < 100)
      pushes++;
   CHECK(pushes < 100 && record_wav.ended(wav));
   setrlimit(RLIMIT_FSIZE, &old);
   CHECK(!record_wav.push_audio(wav, &aud));
   CHECK(!record_wav.finalize(wav));
   record_wav.free(wav);
   CHECK(filestream_read_file(TEST_PATH, &file, &size));
   CHECK(size > 44 && size <= 40002 && !((size - 44) % 4));
   CHECK(le32((uint8_t*)file + 40) == (uint32_t)size - 44);
   CHECK(le32((uint8_t*)file + 4)  == (uint32_t)size - 8);
   CHECK(!memcmp((uint8_t*)file + 44, pcm,
            (size_t)size - 44 < sizeof(pcm) ? (size_t)size - 44 : sizeof(pcm)));
   free(file);
   filestream_delete(TEST_PATH);

   /* No room for any sound */
   now.rlim_cur      = 20;
   setrlimit(RLIMIT_FSIZE, &now);
   if ((wav = (record_wav_t*)start(2, 48000, TEST_PATH)))
   {
      record_wav.push_audio(wav, &aud);
      CHECK(!record_wav.finalize(wav));
      record_wav.free(wav);
   }
   setrlimit(RLIMIT_FSIZE, &old);
   CHECK(!path_is_valid(TEST_PATH));
   return 0;
}
#endif

int main(void)
{
   if (     round_trip(1, 48000, 0)      || round_trip(2, 32040.5, 0)
         || round_trip(4, 44100, 0x33)   || round_trip(6, 48000, 0x3f)
         || round_trip(8, 96000, 0x63f)  || limits())
      return 1;
#ifdef __linux__
   if (full_disk())
      return 1;
#endif
   printf("[pass] WAV recordings read back, sizes and limits\n");
   return 0;
}
