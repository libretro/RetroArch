/* Window starvation must never become an overread, EOF, or rewind.
 * The short heap allocation models the unreadable tail of a reserved file
 * window; ASan makes crossing its resident boundary an immediate failure. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <audio/audio_mixer.h>
#include <formats/audio.h>
#include <formats/rwav.h>

static void put16(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, unsigned v)
{ put16(p,v); put16(p+2,v>>16); }
struct fixture { unsigned char *data; size_t size, offset, unit, per_unit, frames, channels; };
static void rf64_fixture(struct fixture *f, unsigned container)
{
   size_t payload = f->size - f->offset;
   f->data = (unsigned char*)realloc(f->data, f->size + 36); assert(f->data);
   memmove(f->data + 48, f->data + 12, f->size - 12);
   f->size += 36; f->offset += 36;
   memcpy(f->data, container == 1 ? "RF64" : "BW64", 4);
   put32(f->data + 4, 0xFFFFFFFFu);
   memcpy(f->data + 12, "ds64", 4); put32(f->data + 16, 28);
   put32(f->data + 20, (unsigned)f->size - 8); put32(f->data + 24, 0);
   put32(f->data + 28, (unsigned)payload); put32(f->data + 32, 0);
   memset(f->data + 36, 0, 12); /* sample count/dummy and table length */
   put32(f->data + f->offset - 4, 0xFFFFFFFFu);
}

static struct fixture fixture(unsigned format, unsigned bits, unsigned channels)
{
   struct fixture f;
   unsigned container = format >> 16;
   unsigned tag = format & 0xFFFF;
   unsigned fmt = tag == 17 ? 20 : tag == 2 ? 50 : 16;
   size_t payload, i;
   format = tag;
   f.offset = 28 + fmt;
   f.channels = channels;
   f.unit = format == 17 || format == 2 ? 8 * channels : channels * bits/8;
   f.per_unit = format == 17 ? 9 : format == 2 ? 4 : 1;
   f.frames = f.per_unit > 1 ? f.per_unit*2 : 64;
   payload = f.frames/f.per_unit*f.unit;
   f.size = f.offset + payload;
   f.data = (unsigned char*)calloc(1,f.size);
   assert(f.data);
   memcpy(f.data,"RIFF",4); put32(f.data+4,(unsigned)f.size-8);
   memcpy(f.data+8,"WAVEfmt ",8); put32(f.data+16,fmt);
   put16(f.data+20,format); put16(f.data+22,channels);
   put32(f.data+24,48000); put32(f.data+28,(unsigned)(48000*f.unit/f.per_unit));
   put16(f.data+32,(unsigned)f.unit); put16(f.data+34,bits);
   if (fmt > 16) { put16(f.data+36,fmt-18); put16(f.data+38,(unsigned)f.per_unit); }
   if (format == 2)
   {
      static const int coefficients[14] = {256,0,512,-256,0,0,192,64,240,0,460,-208,392,-232};
      put16(f.data+40,7);
      for (i=0;i<14;i++) put16(f.data+42+i*2,(unsigned)coefficients[i]);
   }
   memcpy(f.data+20+fmt,"data",4); put32(f.data+24+fmt,(unsigned)payload);
   if (f.per_unit > 1)
   {
      if (format == 2) { put16(f.data+f.offset+1,16); put16(f.data+f.offset+9,16); }
   }
   else for (i=0;i<f.frames*channels;i++)
   {
      unsigned char *p = f.data+f.offset+i*bits/8;
      if (format == 3)
      {
         if (bits == 64)
         {
            double value = (double)((int)(i%17)-8)/16.0;
            uint64_t encoded;
            memcpy(&encoded, &value, 8);
            put32(p, (uint32_t)encoded); put32(p + 4, (uint32_t)(encoded >> 32));
         }
         else
         {
            float value = (float)((int)(i%17)-8)/16.0f;
            uint32_t encoded;
            memcpy(&encoded,&value,4); put32(p,encoded);
         }
      }
      else if (bits == 8) *p = (unsigned char)(i*13+31);
      else if (bits == 16) put16(p,(unsigned)(int16_t)((int)i*193-12000));
      else if (bits == 32) put32(p, (unsigned)((int)i * 1234567 - 70000000));
      else { unsigned v=(unsigned)((int)i*12345-700000); p[0]=(unsigned char)v; p[1]=(unsigned char)(v>>8); p[2]=(unsigned char)(v>>16); }
   }
   if (container)
      rf64_fixture(&f, container);
   return f;
}
static int read_frames(void *x, bool s16, void *out, size_t frames, size_t *got)
{ return s16 ? audio_transfer_read_s16(x,AUDIO_TYPE_WAV,(int16_t*)out,frames,got)
             : audio_transfer_read_f32(x,AUDIO_TYPE_WAV,(float*)out,frames,got); }
static void transfer_case(unsigned format, unsigned bits, unsigned channels, bool s16)
{
   struct fixture f = fixture(format,bits,channels);
   static float expected_f[256], output_f[256];
   static int16_t expected_i[256], output_i[256];
   void *expected = s16 ? (void*)expected_i : (void*)expected_f;
   void *output = s16 ? (void*)output_i : (void*)output_f;
   size_t sample_size = s16 ? sizeof(int16_t) : sizeof(float);
   size_t prefix = f.offset + (f.per_unit > 1 ? f.unit-1 : 16*f.unit+(f.unit>1 ? 1 : 0));
   size_t first = f.per_unit > 1 ? 0 : 16, got = 0, total;
   uint64_t duration = 0;
   unsigned char *resident = (unsigned char*)malloc(prefix);
   void *ref = audio_transfer_new(AUDIO_TYPE_WAV);
   void *x = audio_transfer_new(AUDIO_TYPE_WAV);
   assert(ref && x && resident);
   audio_transfer_set_buffer_ptr(ref,AUDIO_TYPE_WAV,f.data,f.size);
   assert(audio_transfer_start(ref,AUDIO_TYPE_WAV));
   read_frames(ref,s16,expected,f.frames,&got); assert(got == f.frames);
   audio_transfer_free(ref,AUDIO_TYPE_WAV);
   memcpy(resident,f.data,prefix);
   audio_transfer_set_buffer_ptr(x,AUDIO_TYPE_WAV,resident,f.size);
   audio_transfer_set_avail(x,AUDIO_TYPE_WAV,prefix);
   assert(audio_transfer_start(x,AUDIO_TYPE_WAV));
   assert(audio_transfer_info(x,AUDIO_TYPE_WAV,NULL,NULL,&duration) && duration == f.frames);
   assert(read_frames(x,s16,output,f.frames,&got) == AUDIO_PROCESS_NEXT && got == first);
   assert(!memcmp(output,expected,first*channels*sample_size));
   total = got;
   assert(read_frames(x,s16,output,f.frames,&got) == AUDIO_PROCESS_NEXT && !got);
   if (f.per_unit > 1)
   {
      prefix = f.offset+f.unit;
      resident = (unsigned char*)realloc(resident,prefix); assert(resident);
      memcpy(resident,f.data,prefix);
      audio_transfer_set_buffer_ptr(x,AUDIO_TYPE_WAV,resident,f.size);
      audio_transfer_set_avail(x,AUDIO_TYPE_WAV,prefix);
      assert(read_frames(x,s16,output,f.frames,&got) == AUDIO_PROCESS_NEXT && got == f.per_unit);
      assert(!memcmp(output,expected,got*channels*sample_size)); total += got;
   }
   resident = (unsigned char*)realloc(resident,f.size); assert(resident);
   memcpy(resident,f.data,f.size);
   audio_transfer_set_buffer_ptr(x,AUDIO_TYPE_WAV,resident,f.size);
   audio_transfer_set_avail(x,AUDIO_TYPE_WAV,f.size);
   read_frames(x,s16,output,f.frames,&got); assert(got == f.frames-total);
   assert(!memcmp(output,(const unsigned char*)expected+total*channels*sample_size,got*channels*sample_size));
   assert(read_frames(x,s16,output,1,&got) == AUDIO_PROCESS_END && !got);
   assert(audio_transfer_seek(x,AUDIO_TYPE_WAV,0));
   assert(read_frames(x,s16,output,f.frames,&got) == AUDIO_PROCESS_NEXT && got == first);
   assert(audio_transfer_seek(x,AUDIO_TYPE_WAV,0));
   audio_transfer_set_avail(x,AUDIO_TYPE_WAV,prefix);
   read_frames(x,s16,output,f.frames,&got);
   assert(got == (f.per_unit > 1 ? f.per_unit : first));
   assert(audio_transfer_seek(x,AUDIO_TYPE_WAV,f.frames/2));
   assert(read_frames(x,s16,output,f.frames,&got) == AUDIO_PROCESS_NEXT && !got);
   audio_transfer_set_avail(x,AUDIO_TYPE_WAV,f.size);
   read_frames(x,s16,output,f.frames,&got); assert(got == f.frames-f.frames/2);
   assert(!memcmp(output,(const unsigned char*)expected+(f.frames/2)*channels*sample_size,got*channels*sample_size));
   audio_transfer_set_avail(x,AUDIO_TYPE_WAV,0);
   assert(audio_transfer_seek(x,AUDIO_TYPE_WAV,0));
   read_frames(x,s16,output,f.frames,&got); assert(got == f.frames);
   assert(!memcmp(output,expected,got*channels*sample_size));
   audio_transfer_free(x,AUDIO_TYPE_WAV); free(resident); free(f.data);
}
static unsigned finished;
static void stopped(audio_mixer_sound_t *sound, unsigned reason)
{ (void)sound; if(reason == AUDIO_MIXER_SOUND_FINISHED) finished++; }
static void mixer_case(bool s16, unsigned bits)
{
   struct fixture f=fixture(1,bits,2);
   audio_mixer_sound_t *sound;
   audio_mixer_voice_t *voice;
   static float out_f[128]; static int16_t out_i[128];
   unsigned i;
   if (bits == 32)
      for (i = 0; i < f.frames * 2; i++)
         put32(f.data + f.offset + i * 4,
               (uint32_t)(((int32_t)i * 193 - 12000) * 65536));
   audio_mixer_init(48000); finished=0;
   sound=audio_mixer_load_wav_stream(f.data,f.size); assert(sound);
   audio_mixer_sound_set_avail(sound,f.offset+16*f.unit);
   voice=s16 ? audio_mixer_play_s16(sound,false,AUDIO_MIXER_GAIN_UNITY,"nearest",RESAMPLER_QUALITY_NORMAL,stopped)
             : audio_mixer_play(sound,false,1.0f,"nearest",RESAMPLER_QUALITY_NORMAL,stopped);
   assert(voice);
   memset(out_f,0,sizeof(out_f)); memset(out_i,0,sizeof(out_i));
   if(s16) audio_mixer_mix_s16(out_i,64,AUDIO_MIXER_GAIN_UNITY,false); else audio_mixer_mix(out_f,64,1.0f,false);
   assert(!finished && audio_mixer_voice_buffer_tell(voice)==f.offset+16*f.unit);
   for(i=0;i<128;i++)
   {
      int16_t sample=i<32 ? (int16_t)((int)i*193-12000) : 0;
      if(s16) assert(out_i[i]==sample); else assert(out_f[i]==sample/32768.0f);
   }
   memset(out_f,0,sizeof(out_f)); memset(out_i,0,sizeof(out_i));
   if(s16) audio_mixer_mix_s16(out_i,64,AUDIO_MIXER_GAIN_UNITY,false); else audio_mixer_mix(out_f,64,1.0f,false);
   assert(!finished && audio_mixer_voice_buffer_tell(voice)==f.offset+16*f.unit);
   for(i=0;i<128;i++) assert(s16 ? out_i[i]==0 : out_f[i]==0.0f);
   audio_mixer_voice_set_avail(voice,f.size);
   if(s16) audio_mixer_mix_s16(out_i,64,AUDIO_MIXER_GAIN_UNITY,false); else audio_mixer_mix(out_f,64,1.0f,false);
   for(i=0;i<128;i++)
   {
      int16_t sample=i<96 ? (int16_t)((int)(i+32)*193-12000) : 0;
      if(s16) assert(out_i[i]==sample); else assert(out_f[i]==sample/32768.0f);
   }
   assert(finished==1);
   audio_mixer_stop(voice); audio_mixer_destroy(sound); audio_mixer_done();
}
static int16_t pcm32_reference(uint32_t raw)
{
   int64_t v = raw < 0x80000000u ? (int64_t)raw
         : (int64_t)raw - ((int64_t)1 << 32);
   int64_t rounded = v + 32768;
   int64_t q = rounded >= 0 ? rounded / 65536 : -((-rounded + 65535) / 65536);
   return (int16_t)(q > 32767 ? 32767 : q);
}

static void mix_loaded(audio_mixer_sound_t *sound, const struct fixture *f,
      bool s16, int16_t *out_i, float *out_f)
{
   audio_mixer_voice_t *voice;
   assert(sound);
   voice = s16 ? audio_mixer_play_s16(sound, false, AUDIO_MIXER_GAIN_UNITY,
         "nearest", RESAMPLER_QUALITY_NORMAL, NULL)
         : audio_mixer_play(sound, false, 1.0f,
         "nearest", RESAMPLER_QUALITY_NORMAL, NULL);
   assert(voice);
   memset(out_i, 0, f->frames * 2 * sizeof(*out_i));
   memset(out_f, 0, f->frames * 2 * sizeof(*out_f));
   if (s16) audio_mixer_mix_s16(out_i, (unsigned)f->frames, AUDIO_MIXER_GAIN_UNITY, false);
   else audio_mixer_mix(out_f, (unsigned)f->frames, 1.0f, false);
   audio_mixer_stop(voice);
}

static void pcm32_mix(const struct fixture *f, bool s16,
      int16_t *out_i, float *out_f)
{
   audio_mixer_sound_t *sound = audio_mixer_load_wav(f->data, f->size,
         "nearest", RESAMPLER_QUALITY_NORMAL, s16);
   mix_loaded(sound, f, s16, out_i, out_f);
   audio_mixer_destroy(sound);
}

/* Release the caller's file before the other output mode is built.
 * Check both modes again after switching back. */
static void wav_mode_switch(unsigned tag, unsigned bits, bool initial_s16)
{
   struct fixture f = fixture(tag, bits, 2);
   static int16_t got_i[128], ref_i[128];
   static float got_f[128], ref_f[128];
   audio_mixer_sound_t *sound;
   unsigned pass;
   audio_mixer_init(48000);
   sound = audio_mixer_load_wav(f.data, f.size,
         "nearest", RESAMPLER_QUALITY_NORMAL, initial_s16);
   assert(sound);
   free(f.data);
   f = fixture(tag, bits, 2);
   for (pass = 0; pass < 3; pass++)
   {
      bool s16 = pass == 1 ? initial_s16 : !initial_s16;
      pcm32_mix(&f, s16, ref_i, ref_f);
      mix_loaded(sound, &f, s16, got_i, got_f);
      assert(!memcmp(got_i, ref_i, sizeof(got_i)));
      assert(!memcmp(got_f, ref_f, sizeof(got_f)));
   }
   audio_mixer_destroy(sound);
   audio_mixer_done();
   free(f.data);
}

static unsigned wav_releases;
static void wav_release(void *owner)
{
   assert(owner);
   wav_releases++;
}

/* A lent WAV: the other format is built out of the lender's own bytes,
 * and they go back once - with the sound, or before the load returns
 * when it needs nothing more of them. */
static void wav_owned(bool initial_s16)
{
   struct fixture f = fixture(1, 24, 2);
   static int16_t got_i[128], ref_i[128];
   static float got_f[128], ref_f[128];
   audio_mixer_sound_t *sound;
   unsigned pass;
   size_t i;
   audio_mixer_init(48000);
   wav_releases = 0;
   sound = audio_mixer_load_wav_owned(f.data, f.size, "nearest",
         RESAMPLER_QUALITY_NORMAL, initial_s16, f.data, wav_release);
   assert(sound && !wav_releases);
   for (pass = 0; pass < 2; pass++)
   {
      bool s16 = pass ? !initial_s16 : initial_s16;
      if (pass) /* only bytes read in place show this */
         for (i = f.offset; i < f.size; i++)
            f.data[i] ^= 0x15;
      pcm32_mix(&f, s16, ref_i, ref_f);
      mix_loaded(sound, &f, s16, got_i, got_f);
      assert(!memcmp(got_i, ref_i, sizeof(got_i)));
      assert(!memcmp(got_f, ref_f, sizeof(got_f)));
   }
   assert(!wav_releases);
   audio_mixer_destroy(sound);
   assert(wav_releases == 1);

   /* not a WAV */
   sound = audio_mixer_load_wav_owned(f.data, 8, "nearest",
         RESAMPLER_QUALITY_NORMAL, initial_s16, f.data, wav_release);
   assert(!sound && wav_releases == 2);
   free(f.data);

   /* the mix's own format, copied once; a big-endian host converts */
   f     = initial_s16 ? fixture(1, 16, 2) : fixture(3, 32, 2);
   sound = audio_mixer_load_wav_owned(f.data, f.size, "nearest",
         RESAMPLER_QUALITY_NORMAL, initial_s16, f.data, wav_release);
   assert(sound);
#ifndef MSB_FIRST
   assert(wav_releases == 3);
#endif
   audio_mixer_destroy(sound);
   assert(wav_releases == 3);
   free(f.data);

   /* no mixer rate: parsed, and refused by the build */
   f = fixture(1, 24, 2);
   audio_mixer_init(0);
   sound = audio_mixer_load_wav_owned(f.data, f.size, "nearest",
         RESAMPLER_QUALITY_NORMAL, initial_s16, f.data, wav_release);
   assert(!sound && wav_releases == 4);
   free(f.data);
   audio_mixer_done();
}

/* Compare preloaded compressed sounds with the same samples supplied
 * as PCM16. Distinct predictors in block two exercise scratch reuse. */
static void compressed_mix_case(unsigned tag, unsigned ch)
{
   static int16_t decoded[512], got_i[128], ref_i[128];
   static float got_f[128], ref_f[128];
   struct fixture f = fixture(tag, tag == 6 || tag == 7 ? 8 : 4, ch);
   struct fixture ref = fixture(1, 16, ch);
   rwav_t h;
   unsigned mode;
   size_t i;
   if (f.per_unit > 1)
      for (i = 0; i < 2; i++)
      {
         unsigned c;
         unsigned char *p = f.data + f.offset + i * f.unit;
         memset(p, 0, f.unit);
         for (c = 0; c < ch; c++)
         {
            unsigned sample = 100 + 50 * c + 400 * (unsigned)i;
            if (tag == 17)
               put16(p + 4 * c, sample);
            else
            {
               put16(p + ch + 2 * c, 16);
               put16(p + 3 * ch + 2 * c, sample);
               put16(p + 5 * ch + 2 * c, sample + 10);
            }
         }
         p[f.unit - 1] = 0x31;
      }
   assert(rwav_parse(&h, f.data, f.size) == RWAV_ITERATE_DONE);
   assert(rwav_decode_s16(&h, f.data, 0, f.frames, decoded) == f.frames);
   for (i = 0; i < f.frames * ch; i++)
      put16(ref.data + ref.offset + 2 * i, (uint16_t)decoded[i]);
   ref.frames = f.frames;
   audio_mixer_init(48000);
   for (mode = 0; mode < 2; mode++)
   {
      pcm32_mix(&f, mode != 0, got_i, got_f);
      pcm32_mix(&ref, mode != 0, ref_i, ref_f);
      assert(!memcmp(got_i, ref_i, f.frames * 2 * sizeof(*got_i)));
      assert(!memcmp(got_f, ref_f, f.frames * 2 * sizeof(*got_f)));
   }
   audio_mixer_done();
   free(ref.data);
   free(f.data);
}

static void pcm32_case(unsigned channels, unsigned valid)
{
   static const uint32_t values[] = {0, 1, 0x7FFF, 0x8000, 0xFFFF,
      0x10000, 0x7FFFFFFF, 0x80000000, 0x80008000, 0xFFFF0000,
      0xFFFF7FFF, 0xFFFF8000, 0xFFFFFFFF, 0x12345678, 0xEDCBA988};
   static int16_t expected[512], got_i[512];
   static float units[512], got_f[512];
   static int16_t reference_i[128];
   static float reference_f[128];
   struct fixture f = fixture(1, 32, channels);
   rwav_t parsed, loaded;
   size_t i, n = f.frames * channels, got;
   void *x;
   if (valid)
   {
      static const unsigned char suffix[12] =
         {0,0,0x10,0,0x80,0,0,0xAA,0,0x38,0x9B,0x71};
      unsigned char *data = (unsigned char*)calloc(1, f.size + 24);
      assert(data);
      memcpy(data, f.data, 36);
      memcpy(data + 60, f.data + 36, f.size - 36);
      free(f.data); f.data = data; f.size += 24; f.offset += 24;
      put32(data + 16, 40); put16(data + 20, 0xFFFE);
      put16(data + 36, 22); put16(data + 38, valid);
      put32(data + 44, 1); memcpy(data + 48, suffix, 12);
   }
   /* Even-aligned file samples need not have native int32 alignment. */
   f.data = (unsigned char*)realloc(f.data, f.size + 10); assert(f.data);
   memmove(f.data + f.offset + 2, f.data + f.offset - 8, f.size - f.offset + 8);
   memcpy(f.data + f.offset - 8, "JUNK", 4);
   put32(f.data + f.offset - 4, 2);
   f.data[f.offset] = f.data[f.offset + 1] = 0;
   f.size += 10; f.offset += 10; put32(f.data + 4, (unsigned)f.size - 8);
   for (i = 0; i < n; i++)
   {
      uint32_t raw = values[i % (sizeof(values) / sizeof(values[0]))];
      int64_t signed_value;
      if (valid && valid < 32)
         raw &= 0xFFFFFFFFu << (32 - valid);
      signed_value = raw < 0x80000000u ? (int64_t)raw
            : (int64_t)raw - ((int64_t)1 << 32);
      put32(f.data + f.offset + i * 4, raw);
      expected[i] = pcm32_reference(raw);
      units[i] = (float)((double)signed_value / 2147483648.0);
      assert(rwav_s32(f.data + f.offset + i * 4) == signed_value);
   }
   assert(rwav_parse(&parsed, f.data, f.size) == RWAV_ITERATE_DONE);
   assert(parsed.format == RWAV_FORMAT_PCM && parsed.bitspersample == 32);
   assert(parsed.dataoffset == f.offset && parsed.numsamples == f.frames);
   assert(rwav_decode_s16(&parsed, f.data, 0, f.frames, got_i) == f.frames);
   assert(!memcmp(expected, got_i, n * sizeof(*expected)));
   assert(rwav_load(&loaded, f.data, f.size) == RWAV_ITERATE_DONE);
   for (i = 0; i < n; i++)
   {
      int32_t v;
      memcpy(&v, (const unsigned char*)loaded.samples + i * 4, 4);
      assert(v == rwav_s32(f.data + f.offset + i * 4));
   }
   rwav_free(&loaded);
   x = audio_transfer_new(AUDIO_TYPE_WAV); assert(x);
   audio_transfer_set_buffer_ptr(x, AUDIO_TYPE_WAV, f.data, f.size);
   assert(audio_transfer_start(x, AUDIO_TYPE_WAV));
   assert(audio_transfer_read_s16(x, AUDIO_TYPE_WAV, got_i, 7, &got)
         == AUDIO_PROCESS_NEXT && got == 7);
   assert(!memcmp(expected, got_i, 7 * channels * sizeof(*expected)));
   assert(audio_transfer_read_f32(x, AUDIO_TYPE_WAV, got_f, f.frames, &got)
         == AUDIO_PROCESS_NEXT && got == f.frames - 7);
   assert(!memcmp(units + 7 * channels, got_f, got * channels * sizeof(*units)));
   assert(audio_transfer_seek(x, AUDIO_TYPE_WAV, 0));
   assert(audio_transfer_read_f32(x, AUDIO_TYPE_WAV, got_f, f.frames, &got)
         == AUDIO_PROCESS_NEXT && got == f.frames);
   assert(!memcmp(units, got_f, n * sizeof(*units)));
   audio_transfer_free(x, AUDIO_TYPE_WAV);
   {
      unsigned s16;
      audio_mixer_init(48000);
      for (s16 = 0; s16 < 2; s16++)
      {
         pcm32_mix(&f, s16 != 0, got_i, got_f);
         if (channels <= 2)
            for (i = 0; i < f.frames * 2; i++)
            {
               size_t sample = channels == 1 ? i / 2 : i;
               if (s16) assert(got_i[i] == expected[sample]);
               else assert(got_f[i] == units[sample]);
            }
         else
         {
            struct fixture ref = fixture(s16 ? 1 : 3, s16 ? 16 : 32, channels);
            for (i = 0; i < n; i++)
               if (s16) put16(ref.data + ref.offset + i * 2, (uint16_t)expected[i]);
               else
               {
                  uint32_t encoded;
                  memcpy(&encoded, units + i, 4);
                  put32(ref.data + ref.offset + i * 4, encoded);
               }
            pcm32_mix(&ref, s16 != 0, reference_i, reference_f);
            if (s16) assert(!memcmp(got_i, reference_i, f.frames * 2 * sizeof(*got_i)));
            else assert(!memcmp(got_f, reference_f, f.frames * 2 * sizeof(*got_f)));
            free(ref.data);
         }
      }
      audio_mixer_done();
   }
   free(f.data);
}

static void same_floats(const float *a, const float *b, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
      assert(a[i] == b[i] || (a[i] != a[i] && b[i] != b[i]));
}

static void float64_case(unsigned channels, bool extensible)
{
   static const double values[] = {0.0, -0.0, 1.0, -1.0, 0.5, -0.5,
      1.0/65536.0, -1.0/65536.0,
      1.0/65536.0 - 1.0/17592186044416.0,
      -1.0/65536.0 + 1.0/17592186044416.0,
      0.99999, -0.99999, 2.0, -2.0, DBL_MAX, -DBL_MAX};
   static const int16_t expected_values[] = {0,0,32767,-32768,16384,-16384,
      1,-1,0,0,32767,-32768,32767,-32768,32767,-32768};
   static int16_t expected[512], got_i[512], reference_i[128];
   static float units[512], got_f[512], reference_f[128];
   struct fixture f = fixture(3, 64, channels);
   rwav_t parsed, loaded;
   void *x;
   size_t i, n = f.frames * channels, got;
   if (extensible)
   {
      static const unsigned char suffix[12] =
         {0,0,0x10,0,0x80,0,0,0xAA,0,0x38,0x9B,0x71};
      unsigned char *data = (unsigned char*)calloc(1, f.size + 24);
      assert(data);
      memcpy(data, f.data, 36); memcpy(data + 60, f.data + 36, f.size - 36);
      free(f.data); f.data = data; f.size += 24; f.offset += 24;
      put32(data + 4, (unsigned)f.size - 8); put32(data + 16, 40);
      put16(data + 20, 0xFFFE); put16(data + 36, 22); put16(data + 38, 64);
      put32(data + 44, 3); memcpy(data + 48, suffix, 12);
   }
   for (i = 0; i < n; i++)
   {
      size_t k = i % 19;
      uint64_t bits;
      if (k < 16)
      {
         memcpy(&bits, values + k, 8);
         expected[i] = expected_values[k];
         if (k < 14) units[i] = (float)values[k];
         else
         {
            uint32_t infinity = k == 14 ? 0x7F800000u : 0xFF800000u;
            memcpy(units + i, &infinity, 4);
         }
      }
      else
      {
         uint32_t word = k == 16 ? 0x7FF00000u
               : (k == 17 ? 0xFFF00000u : 0x7FF80000u);
         uint32_t single = k == 16 ? 0x7F800000u
               : (k == 17 ? 0xFF800000u : 0x7FC00000u);
         bits = (uint64_t)word << 32;
         memcpy(units + i, &single, 4);
         expected[i] = 0;
      }
      put32(f.data + f.offset + i * 8, (uint32_t)bits);
      put32(f.data + f.offset + i * 8 + 4, (uint32_t)(bits >> 32));
   }
   assert(rwav_parse(&parsed, f.data, f.size) == RWAV_ITERATE_DONE);
   assert(parsed.format == RWAV_FORMAT_FLOAT && parsed.bitspersample == 64);
   assert(rwav_decode_s16(&parsed, f.data, 0, f.frames, got_i) == f.frames);
   assert(!memcmp(expected, got_i, n * sizeof(*expected)));
   assert(rwav_load(&loaded, f.data, f.size) == RWAV_ITERATE_DONE);
   for (i = 0; i < n; i++)
   {
      uint64_t native;
      memcpy(&native, (const unsigned char*)loaded.samples + i * 8, 8);
      assert(native == rwav_u64(f.data + f.offset + i * 8));
   }
   rwav_free(&loaded);
   x = audio_transfer_new(AUDIO_TYPE_WAV); assert(x);
   audio_transfer_set_buffer_ptr(x, AUDIO_TYPE_WAV, f.data, f.size);
   assert(audio_transfer_start(x, AUDIO_TYPE_WAV));
   assert(audio_transfer_read_s16(x, AUDIO_TYPE_WAV, got_i, 7, &got)
         == AUDIO_PROCESS_NEXT && got == 7);
   assert(!memcmp(expected, got_i, 7 * channels * sizeof(*expected)));
   assert(audio_transfer_read_f32(x, AUDIO_TYPE_WAV, got_f, f.frames, &got)
         == AUDIO_PROCESS_NEXT && got == f.frames - 7);
   same_floats(units + 7 * channels, got_f, got * channels);
   assert(audio_transfer_seek(x, AUDIO_TYPE_WAV, 0));
   audio_transfer_read_s16(x, AUDIO_TYPE_WAV, got_i, f.frames, &got);
   assert(got == f.frames && !memcmp(expected, got_i, n * sizeof(*expected)));
   assert(audio_transfer_seek(x, AUDIO_TYPE_WAV, 0));
   audio_transfer_read_f32(x, AUDIO_TYPE_WAV, got_f, f.frames, &got);
   assert(got == f.frames); same_floats(units, got_f, n);
   audio_transfer_free(x, AUDIO_TYPE_WAV);
   audio_mixer_init(48000);
   {
      unsigned s16;
      for (s16 = 0; s16 < 2; s16++)
      {
         struct fixture ref = fixture(s16 ? 1 : 3, s16 ? 16 : 32, channels);
         for (i = 0; i < n; i++)
            if (s16) put16(ref.data + ref.offset + i * 2, (uint16_t)expected[i]);
            else
            {
               uint32_t encoded;
               memcpy(&encoded, units + i, 4);
               put32(ref.data + ref.offset + i * 4, encoded);
            }
         pcm32_mix(&f, s16 != 0, got_i, got_f);
         pcm32_mix(&ref, s16 != 0, reference_i, reference_f);
         if (s16) assert(!memcmp(got_i, reference_i, f.frames * 2 * sizeof(*got_i)));
         else same_floats(got_f, reference_f, f.frames * 2);
         free(ref.data);
      }
   }
   audio_mixer_done(); free(f.data);
}

static void float64_iterator_span(void)
{
   struct fixture f = fixture(3, 64, 1);
   rwav_t loaded;
   size_t i;
   f.size = f.offset + 1025 * 8;
   f.data = (unsigned char*)realloc(f.data, f.size); assert(f.data);
   put32(f.data + 4, (unsigned)f.size - 8);
   put32(f.data + f.offset - 4, 1025 * 8);
   for (i = 0; i < 1025; i++)
   {
      double value = (double)(i % 31) / 32.0;
      uint64_t bits;
      memcpy(&bits, &value, 8);
      put32(f.data + f.offset + i * 8, (uint32_t)bits);
      put32(f.data + f.offset + i * 8 + 4, (uint32_t)(bits >> 32));
   }
   assert(rwav_load(&loaded, f.data, f.size) == RWAV_ITERATE_DONE);
   assert(loaded.numsamples == 1025);
   for (i = 0; i < 1025; i++)
   {
      uint64_t native;
      memcpy(&native, (const unsigned char*)loaded.samples + i * 8, 8);
      assert(native == rwav_u64(f.data + f.offset + i * 8));
   }
   rwav_free(&loaded); free(f.data);
}

static void rf64_cases(void)
{
   static const unsigned formats[][3] = {{1,8,1}, {1,16,2}, {1,24,2},
      {1,32,2}, {3,32,2}, {3,64,2}, {6,8,1}, {7,8,1}, {17,4,1}, {2,4,1}};
   static int16_t expected[256], got_i[256], mix_i[128];
   static float got_f[128], mix_f[128];
   unsigned container, f, output;
   for (container = 1; container <= 2; container++)
      for (f = 0; f < sizeof(formats) / sizeof(formats[0]); f++)
      {
         struct fixture plain = fixture(formats[f][0], formats[f][1], formats[f][2]);
         struct fixture wide = fixture((container << 16) | formats[f][0],
               formats[f][1], formats[f][2]);
         rwav_t a, b;
         size_t skip = 99;
         assert(rwav_parse(&a, plain.data, plain.size) == RWAV_ITERATE_DONE);
         assert(rwav_parse(&b, wide.data, wide.size) == RWAV_ITERATE_DONE);
         assert(b.dataoffset == a.dataoffset + 36 && b.numsamples == a.numsamples);
         assert(audio_transfer_sniff_type(wide.data, wide.size, &skip) == AUDIO_TYPE_WAV && !skip);
         assert(rwav_decode_s16(&a, plain.data, 0, plain.frames, expected) == plain.frames);
         assert(rwav_decode_s16(&b, wide.data, 0, wide.frames, got_i) == wide.frames);
         assert(!memcmp(expected, got_i, plain.frames * plain.channels * 2));
         for (output = 0; output < 2; output++)
            transfer_case((container << 16) | formats[f][0], formats[f][1],
                  formats[f][2], output != 0);
         audio_mixer_init(48000);
         for (output = 0; output < 2; output++)
         {
            pcm32_mix(&wide, output != 0, mix_i, mix_f);
            pcm32_mix(&plain, output != 0, got_i, got_f);
            if (output) assert(!memcmp(mix_i, got_i, wide.frames * 2 * sizeof(*mix_i)));
            else same_floats(mix_f, got_f, wide.frames * 2);
         }
         audio_mixer_done();
         free(plain.data); free(wide.data);
      }
   for (container = 1; container <= 2; container++)
   {
      struct fixture f = fixture((container << 16) | 1, 16, 2);
      rwav_t header;
      size_t n;
      static const unsigned offsets[] = {12,16,16,20,44,52};
      static const uint32_t values[] = {0,27,0xFFFFFFFFu,0,1,0xFFFFFFFFu};
      for (n = 0; n <= f.offset; n++)
         assert(rwav_parse(&header, f.data, n) == RWAV_ITERATE_ERROR);
      for (n = 0; n < sizeof(offsets) / sizeof(offsets[0]); n++)
      {
         unsigned off = offsets[n];
         unsigned char saved[4];
         memcpy(saved, f.data + off, 4); put32(f.data + off, values[n]);
         assert(rwav_parse(&header, f.data, f.size) == RWAV_ITERATE_ERROR);
         memcpy(f.data + off, saved, 4);
      }
      put32(f.data + 28, 8);
      assert(rwav_parse(&header, f.data, f.size) == RWAV_ITERATE_DONE && header.numsamples == 2);
      put32(f.data + 32, 1); /* 4 GiB + 8, not eight bytes. */
      assert(rwav_parse(&header, f.data, f.size) == RWAV_ITERATE_DONE && header.numsamples == f.frames);
      if (sizeof(size_t) > 4)
      {
         uint64_t payload = ((uint64_t)1 << 32) + 8;
         uint64_t full_riff = payload + f.offset - 8;
         put32(f.data + 20, (uint32_t)full_riff);
         put32(f.data + 24, (uint32_t)(full_riff >> 32));
         /* Header-only parsing permits a logical file span with only
          * the prefix resident; no large allocation or payload read. */
         assert(rwav_parse(&header, f.data, (size_t)payload + f.offset) == RWAV_ITERATE_DONE);
         assert(header.subchunk2size == payload && header.numsamples == payload / 4);
         put32(f.data + 20, (unsigned)f.size - 8); put32(f.data + 24, 0);
      }
      put32(f.data + f.offset - 4, 4); /* Literal size wins over ds64. */
      assert(rwav_parse(&header, f.data, f.size) == RWAV_ITERATE_DONE && header.numsamples == 1);
      put32(f.data + f.offset - 4, 0xFFFFFFFFu);
      put32(f.data + 4, (unsigned)f.offset); /* Literal outer size wins. */
      assert(rwav_parse(&header, f.data, f.size) == RWAV_ITERATE_DONE && header.numsamples == 2);
      free(f.data);
   }
   puts("PASS: RF64/BW64 sizes, prefixes, malformed ds64, all WAV codecs, sniff, seek, windows and mixers");
}

static void insert_fact(struct fixture *f, uint32_t count, bool before_fmt,
      unsigned container)
{
   size_t at = before_fmt ? (container ? 48 : 12) : f->offset - 8;
   f->data = (unsigned char*)realloc(f->data, f->size + 12); assert(f->data);
   memmove(f->data + at + 12, f->data + at, f->size - at);
   f->size += 12; f->offset += 12;
   memcpy(f->data + at, "fact", 4); put32(f->data + at + 4, 4);
   put32(f->data + at + 8, count);
   if (container) put32(f->data + 20, (unsigned)f->size - 8);
   else put32(f->data + 4, (unsigned)f->size - 8);
}

/* The case retains its encoded fixture after each stream is destroyed. */
static void keep_fixture(void *owner) { (void)owner; }

static void adpcm_fact_cases(void)
{
   static int16_t expected[64], got_i[64], reference_i[64];
   static float got_f[64], reference_f[64];
   unsigned codec, channels, container, order, k, cases = 0;
   for (codec = 0; codec < 2; codec++)
     for (channels = 1; channels <= 2; channels++)
      for (container = 0; container < 3; container++)
         for (order = 0; order < 2; order++)
            for (k = 0; k < 11; k++)
            {
               unsigned tag = codec ? 17 : 2;
               struct fixture f = fixture((container << 16) | tag, 4, 1);
               size_t capacity = f.frames, spb = f.per_unit, wanted, got, offset, length;
               uint32_t count = k == 0 ? 0 : k == 1 ? 1
                     : k == 2 ? (uint32_t)spb - 1 : k == 3 ? (uint32_t)spb
                     : k == 4 ? (uint32_t)spb + 1 : k == 5 ? (uint32_t)capacity - 1
                     : k == 6 ? (uint32_t)capacity : k == 7 ? (uint32_t)capacity + 13
                     : 0xFFFFFFFFu;
               rwav_t header, loaded;
               void *x;
               uint64_t duration = 0;
               unsigned block, output;
               if (channels == 2)
               {
                  unsigned shift = container ? 36 : 0;
                  f.unit *= 2; f.channels = 2;
                  f.size = f.offset + f.unit * 2;
                  f.data = (unsigned char*)realloc(f.data, f.size); assert(f.data);
                  put16(f.data + 22 + shift, 2);
                  put32(f.data + 28 + shift, (unsigned)(48000 * f.unit / spb));
                  put16(f.data + 32 + shift, (unsigned)f.unit);
                  if (container)
                  {
                     put32(f.data + 20, (unsigned)f.size - 8);
                     put32(f.data + 28, (unsigned)f.unit * 2);
                  }
                  else
                  {
                     put32(f.data + 4, (unsigned)f.size - 8);
                     put32(f.data + f.offset - 4, (unsigned)f.unit * 2);
                  }
               }
               memset(f.data + f.offset, 0, f.unit * 2);
               for (block = 0; block < 2; block++)
               {
                  unsigned char *p = f.data + f.offset + block * f.unit;
                  unsigned c;
                  if (codec)
                     for (c = 0; c < channels; c++)
                        put16(p + c * 4, (uint16_t)(c ? -555 : (block ? -717 : 310)));
                  else
                     for (c = 0; c < channels; c++)
                     {
                        put16(p + channels + c * 2, 16);
                        put16(p + channels * 3 + c * 2,
                              (uint16_t)(c ? -555 : (block ? -717 : 310)));
                        put16(p + channels * 5 + c * 2, (uint16_t)(block ? 211 : -123));
                     }
               }
               assert(rwav_parse(&header, f.data, f.size) == RWAV_ITERATE_DONE);
               assert(rwav_decode_s16(&header, f.data, 0, capacity, expected) == capacity);
               if (k != 9) insert_fact(&f, count, order != 0, container);
               if (container)
               {
                  put32(f.data + 36, k == 10 ? 1 : (unsigned)spb + 1);
                  put32(f.data + 40, k == 10 ? 1 : 0);
               }
               wanted = capacity;
               if (k != 9 && count != 0xFFFFFFFFu)
               {
                  if (count && count < capacity) wanted = count;
               }
               else if (container == 1 && k != 10) wanted = spb + 1;
               assert(rwav_parse(&header, f.data, f.size) == RWAV_ITERATE_DONE);
               assert(header.numsamples == wanted && header.subchunk2size == f.unit * 2);
               assert(audio_transfer_sniff_type(f.data, f.size, NULL) == AUDIO_TYPE_WAV);
               assert(rwav_decode_s16(&header, f.data, 0, capacity, got_i) == wanted);
               assert(!memcmp(expected, got_i, wanted * channels * sizeof(*expected)));
               /* Compare direct float stores at every block entry point,
                * including reads through the final trimmed block. */
               for (offset = 0; offset <= wanted; offset++)
               {
                  size_t sample;
                  got = rwav_decode_adpcm_f32(&header, f.data, offset, capacity, got_f);
                  assert(got == wanted - offset);
                  for (sample = 0; sample < got * channels; sample++)
                     assert(got_f[sample] == expected[offset * channels + sample] / 32768.0f);
                  if (got > 1)
                  {
                     got_f[channels] = 2.0f;
                     assert(rwav_decode_adpcm_f32(&header, f.data, offset, 1, got_f) == 1);
                     assert(got_f[channels] == 2.0f);
                  }
               }
               assert(!rwav_decode_s16(&header, f.data, wanted, 1, got_i));
               assert(rwav_frame_extent(&header, wanted - 1, 2, &offset, &length));
               assert(length == f.unit && offset == f.offset + ((wanted - 1) / spb) * f.unit);
               assert(rwav_decode_s16_at(&header, f.data + offset, offset,
                     wanted - 1, 2, got_i) == 1);
               assert(!memcmp(got_i, expected + (wanted - 1) * channels, channels * sizeof(*got_i)));
               assert(!rwav_frame_extent(&header, wanted, 1, &offset, &length));
               assert(rwav_load(&loaded, f.data, f.size) == RWAV_ITERATE_DONE);
               assert(loaded.numsamples == wanted && loaded.subchunk2size == f.unit * 2);
               assert(!memcmp(loaded.samples, f.data + f.offset, f.unit * 2));
               rwav_free(&loaded);
               x = audio_transfer_new(AUDIO_TYPE_WAV); assert(x);
               audio_transfer_set_buffer_ptr(x, AUDIO_TYPE_WAV, f.data, f.size);
               audio_transfer_set_avail(x, AUDIO_TYPE_WAV, f.offset + f.unit - 1);
               assert(audio_transfer_start(x, AUDIO_TYPE_WAV));
               assert(audio_transfer_info(x, AUDIO_TYPE_WAV, NULL, NULL, &duration) && duration == wanted);
               assert(audio_transfer_read_s16(x, AUDIO_TYPE_WAV, got_i, capacity, &got)
                     == AUDIO_PROCESS_NEXT && !got);
               audio_transfer_set_avail(x, AUDIO_TYPE_WAV, f.offset + f.unit);
               audio_transfer_read_s16(x, AUDIO_TYPE_WAV, got_i, capacity, &got);
               assert(got == (wanted < spb ? wanted : spb));
               assert(!memcmp(expected, got_i, got * channels * sizeof(*expected)));
               audio_transfer_set_avail(x, AUDIO_TYPE_WAV, f.size);
               assert(audio_transfer_seek(x, AUDIO_TYPE_WAV, wanted - 1));
               audio_transfer_read_f32(x, AUDIO_TYPE_WAV, got_f, capacity, &got);
               assert(!got); /* Seek restarts at the permanent resident head. */
               audio_transfer_set_avail(x, AUDIO_TYPE_WAV, f.size);
               audio_transfer_read_f32(x, AUDIO_TYPE_WAV, got_f, capacity, &got);
               assert(got == 1 && got_f[0] == expected[(wanted - 1) * channels] / 32768.0f);
               if (channels == 2) assert(got_f[1] == expected[(wanted - 1) * channels + 1] / 32768.0f);
               assert(audio_transfer_read_f32(x, AUDIO_TYPE_WAV, got_f, 1, &got)
                     == AUDIO_PROCESS_END && !got);
               assert(!audio_transfer_seek(x, AUDIO_TYPE_WAV, wanted + 1));
               assert(audio_transfer_seek(x, AUDIO_TYPE_WAV, 0));
               audio_transfer_set_avail(x, AUDIO_TYPE_WAV, f.size);
               audio_transfer_read_s16(x, AUDIO_TYPE_WAV, got_i, capacity, &got);
               assert(got == wanted && !memcmp(expected, got_i, wanted * channels * sizeof(*expected)));
               audio_transfer_free(x, AUDIO_TYPE_WAV);
               /* A truncated payload still stops at complete encoded blocks. */
               assert(rwav_parse(&header, f.data, f.size - f.unit) == RWAV_ITERATE_DONE);
               assert(header.numsamples == (wanted < spb ? wanted : spb));
               audio_mixer_init(48000);
               for (output = 0; output < 2; output++)
               {
                  struct fixture ref = fixture(1, 16, channels);
                  size_t i;
                  ref.size = ref.offset + wanted * channels * 2;
                  put32(ref.data + 4, (unsigned)ref.size - 8);
                  put32(ref.data + ref.offset - 4, (unsigned)wanted * channels * 2);
                  for (i = 0; i < wanted * channels; i++) put16(ref.data + ref.offset + i * 2, (uint16_t)expected[i]);
                  f.frames = ref.frames = capacity + 1;
                  pcm32_mix(&f, output != 0, got_i, got_f);
                  pcm32_mix(&ref, output != 0, reference_i, reference_f);
                  if (output) assert(!memcmp(got_i, reference_i, (capacity + 1) * 2 * sizeof(*got_i)));
                  else same_floats(got_f, reference_f, (capacity + 1) * 2);
                  {
                     audio_mixer_sound_t *sound = audio_mixer_load_wav_stream(f.data, f.size);
                     audio_mixer_voice_t *voice;
                     assert(sound);
                     audio_mixer_sound_set_data_owner(sound, f.data, keep_fixture);
                     voice = output ? audio_mixer_play_s16(sound, false, AUDIO_MIXER_GAIN_UNITY,
                           "nearest", RESAMPLER_QUALITY_NORMAL, NULL)
                           : audio_mixer_play(sound, false, 1.0f,
                           "nearest", RESAMPLER_QUALITY_NORMAL, NULL);
                     assert(voice);
                     memset(got_i, 0, sizeof(got_i)); memset(got_f, 0, sizeof(got_f));
                     if (output) audio_mixer_mix_s16(got_i, (unsigned)capacity + 1, AUDIO_MIXER_GAIN_UNITY, false);
                     else audio_mixer_mix(got_f, (unsigned)capacity + 1, 1.0f, false);
                     if (output) assert(!memcmp(got_i, reference_i, (capacity + 1) * 2 * sizeof(*got_i)));
                     else same_floats(got_f, reference_f, (capacity + 1) * 2);
                     audio_mixer_stop(voice); audio_mixer_destroy(sound);
                  }
                  free(ref.data);
               }
               audio_mixer_done();
               if (k == 1)
               {
                  size_t fact = order ? (container ? 48 : 12) : f.offset - 20;
                  put32(f.data + fact + 4, 3); /* Too short to carry a count. */
                  assert(rwav_parse(&header, f.data, f.size) == RWAV_ITERATE_DONE);
                  assert(header.numsamples == (container == 1 ? spb + 1 : capacity));
               }
               free(f.data); cases++;
            }
   for (codec = 0; codec < 4; codec++)
   {
      unsigned tag = codec == 0 ? 1 : codec == 1 ? 3 : codec == 2 ? 6 : 7;
      struct fixture f = fixture(tag, tag == 3 ? 64 : tag == 1 ? 16 : 8, 1);
      rwav_t header;
      insert_fact(&f, 1, false, 0);
      assert(rwav_parse(&header, f.data, f.size) == RWAV_ITERATE_DONE && header.numsamples == f.frames);
      free(f.data);
   }
   {
      struct fixture f = fixture(17, 4, 1);
      rwav_t header;
      size_t span;
      insert_fact(&f, 0xFFFFFFFFu, false, 0);
      span = (size_t)0xFFFFFF00u + f.offset;
      put32(f.data + 4, (uint32_t)span - 8);
      put32(f.data + f.offset - 4, 0xFFFFFF00u);
      /* In RIFF this is a literal count; only RF64 replaces the sentinel.
       * Its limit also avoids a padded-frame multiply overflow on 32-bit. */
      assert(rwav_parse(&header, f.data, span) == RWAV_ITERATE_DONE);
      assert(header.numsamples == (size_t)0xFFFFFFFFu);
      free(f.data);
   }
   printf("PASS: ADPCM fact/RF64 frame limits, windows, EOF, seek and both mixers (%u cases)\n", cases);
}

int main(void)
{
   unsigned s16;
   for(s16=0;s16<2;s16++)
   {
      transfer_case(1,8,1,s16!=0); transfer_case(1,16,2,s16!=0);
      transfer_case(1,24,2,s16!=0); transfer_case(3,32,2,s16!=0);
      transfer_case(3,64,1,s16!=0); transfer_case(3,64,2,s16!=0);
      transfer_case(1,32,1,s16!=0); transfer_case(1,32,2,s16!=0);
      transfer_case(6,8,1,s16!=0); transfer_case(7,8,1,s16!=0);
      transfer_case(17,4,1,s16!=0); transfer_case(2,4,1,s16!=0);
      wav_mode_switch(1, 16, s16 != 0);
      wav_mode_switch(3, 32, s16 != 0);
      wav_owned(s16 != 0);
      mixer_case(s16!=0, 16); mixer_case(s16!=0, 32);
   }
   {
      static const unsigned valid_bits[] = {0, 16, 20, 24, 32};
      unsigned ch, v;
      for (ch = 1; ch <= 8; ch++)
      {
         compressed_mix_case(2, ch);
         compressed_mix_case(17, ch);
         compressed_mix_case(6, ch);
         compressed_mix_case(7, ch);
      }
      for (ch = 1; ch <= 8; ch++)
         for (v = 0; v < sizeof(valid_bits) / sizeof(valid_bits[0]); v++)
            pcm32_case(ch, valid_bits[v]);
   }
   puts("PASS: PCM32 integer boundaries, raw/extensible headers, 1-8 channels, owned payload, mixed reads and float/S16 mixers");
   {
      unsigned ch;
      for (ch = 1; ch <= 8; ch++)
      {
         float64_case(ch, false); float64_case(ch, true);
      }
   }
   puts("PASS: float64 WAV precision, finite/non-finite boundaries, raw/extensible headers, owned payload and 1-8 channel mixers");
   float64_iterator_span();
   rf64_cases();
   adpcm_fact_cases();
   puts("PASS: WAV-only resident bounds, short allocations, partial PCM/ADPCM, starvation, growth, rewind and float/S16 mixer resume");
   return 0;
}
