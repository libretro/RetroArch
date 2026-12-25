/* Exercise the actual audio helpers and their allocation-failure contracts. */
#define record_ffmpeg audio_growth_driver
#include "../../../record/drivers/record_ffmpeg.c"
#undef record_ffmpeg

static unsigned fail_at, realloc_calls, pair_calls;
void *__real_av_realloc(void *ptr, size_t size);
void *__wrap_av_realloc(void *ptr, size_t size)
{
   if (fail_at && ++realloc_calls == fail_at)
      return NULL;
   return __real_av_realloc(ptr, size);
}
static void pair_copy(void *data, struct resampler_data *info)
{
   (void)data;
   pair_calls++;
   memcpy(info->data_out, info->data_in, info->input_frames * 2 * sizeof(float));
   info->output_frames = info->input_frames;
}
static void pair_half_rate(void *data, struct resampler_data *info)
{
   size_t f;
   (void)data;
   info->output_frames = info->input_frames / 2;
   for (f = 0; f < info->output_frames; f++)
      memcpy(info->data_out + f * 2, info->data_in + f * 4, 2 * sizeof(float));
}
static void release_buffers(ffmpeg_t *ff)
{
   av_free(ff->audio.float_conv);
   av_free(ff->audio.resample_out);
   av_free(ff->audio.fixed_conv);
   av_free(ff->audio.planar_buf);
   av_free(ff->audio.buffer);
   av_free(ff->audio.pair_in);
   av_free(ff->audio.pair_out);
   if (ff->audio.resampler_int16)
      sinc_resampler_int16_free(ff->audio.resampler_int16);
   av_frame_free(&ff->audio.frame);
   avcodec_free_context(&ff->audio.codec);
   free(ff);
}
static int conversion_growth(unsigned stage, unsigned channels, bool integer)
{
   ffmpeg_t *ff = (ffmpeg_t*)calloc(1, sizeof(*ff));
   struct record_audio_data aud = {0};
   retro_resampler_t resampler = {0};
   int16_t input[64];
   unsigned i;
   bool wider = channels != 2;
   int failed = 0;
   if (!ff) return 1;
   for (i = 0; i < 64; i++) input[i] = (int16_t)(100 + i);
   ff->params.channels = channels;
   ff->audio.ratio = 1.0;
   ff->audio.use_float = !integer;
   if (wider)
   {
      resampler.process = pair_copy;
      ff->audio.resampler = &resampler;
   }
   if (integer)
   {
      ff->audio.resampler_int16 = sinc_resampler_int16_init(1.0, SINC_INT16_QUALITY_NORMAL);
      if (!ff->audio.resampler_int16) { release_buffers(ff); return 1; }
   }
   aud.data = input; aud.frames = 8;
   fail_at = stage; realloc_calls = pair_calls = 0;
   if (ffmpeg_push_audio_thread(ff, &aud, true) || !ff->encode_failed
         || realloc_calls != stage || (!wider && aud.data != input) || aud.frames != 8 || pair_calls)
      failed = 1;
   fail_at = 0;
   aud.data = input; aud.frames = 8;
   if (!ffmpeg_audio_resample(ff, &aud)) failed = 1;
   if (integer)
   {
      if (aud.data != ff->audio.fixed_conv || ff->audio.fixed_conv_frames < 24)
         failed = 1;
   }
   else
   {
      const float *output = (const float*)aud.data;
      if (aud.frames != 8 || (wider && pair_calls != (channels + 1) / 2)
            || (wider && ff->audio.float_conv)
            || (!wider && (!ff->audio.float_conv || ff->audio.float_conv_frames < 8))
            || (channels == 1 && (ff->audio.resample_out || aud.data != ff->audio.pair_out))
            || (channels > 2 && (!ff->audio.resample_out || ff->audio.resample_out_frames < 24))
            || (!wider && ff->audio.resample_out) || ff->audio.fixed_conv)
         failed = 1;
      else for (i = 0; i < 8 * channels; i++)
         if (output[i] != input[i] / 32768.0f) failed = 1;
   }
   release_buffers(ff);
   if (failed) fprintf(stderr, "audio growth stage %u wider=%d integer=%d failed\n", stage, wider, integer);
   return failed;
}
static int fixed_downsample_capacity(void)
{
   ffmpeg_t *ff = (ffmpeg_t*)calloc(1, sizeof(*ff));
   struct record_audio_data aud = {0};
   retro_resampler_t resampler = {0};
   int16_t input[128];
   unsigned i;
   int failed;
   if (!ff) return 1;
   for (i = 0; i < 128; i++) input[i] = (int16_t)(i - 64);
   ff->params.channels = 2;
   ff->audio.ratio = 0.5;
   resampler.process = pair_half_rate;
   ff->audio.resampler = &resampler;
   aud.data = input;
   aud.frames = 64;
   failed = !ffmpeg_audio_resample(ff, &aud) || aud.frames != 32
         || ff->audio.fixed_conv_frames != ff->audio.resample_out_frames
         || ff->audio.fixed_conv_frames >= 64;
   if (!failed)
      for (i = 0; i < 64; i++)
         if (((const int16_t*)aud.data)[i] != input[4 * (i / 2) + i % 2])
            failed = 1;
   release_buffers(ff);
   return failed;
}

static int direct_float_tail(void)
{
   const int16_t input[] = { -32768, 32767, 1, -1 };
   struct record_audio_data aud = {0};
   ffmpeg_t *ff = (ffmpeg_t*)calloc(1, sizeof(*ff));
   unsigned i;
   int failed = 1;
   if (!ff) return 1;
   ff->audio.codec = avcodec_alloc_context3(NULL);
   ff->audio.buffer = (uint8_t*)av_malloc(8 * sizeof(float));
   if (ff->audio.codec && ff->audio.buffer)
   {
      ff->params.channels = 2;
      ff->audio.use_float = true;
      ff->audio.sample_size = sizeof(float);
      ff->audio.codec->frame_size = 4;
      aud.data = input;
      aud.frames = 1;
      failed = !ffmpeg_push_audio_thread(ff, &aud, true) || ff->audio.float_conv
            || ff->audio.frames_in_buffer != 1;
      aud.data = input + 2;
      if (!ffmpeg_push_audio_thread(ff, &aud, true) || ff->audio.float_conv
            || ff->audio.frames_in_buffer != 2)
         failed = 1;
      for (i = 0; i < 4; i++)
         if (((float*)ff->audio.buffer)[i] != input[i] / 32768.0f)
            failed = 1;
   }
   release_buffers(ff);
   return failed;
}

static int planar_growth(unsigned channels, bool floating)
{
   ffmpeg_t *ff = (ffmpeg_t*)calloc(1, sizeof(*ff));
   unsigned i, ch;
   int failed = 0;
   if (!ff) return 1;
   ff->params.channels = channels;
   ff->audio.is_planar = true;
   ff->audio.use_float = floating;
   ff->audio.sample_size = floating ? sizeof(float) : sizeof(int16_t);
   ff->audio.frames_in_buffer = 8;
   ff->audio.frame = av_frame_alloc();
   ff->audio.codec = avcodec_alloc_context3(NULL);
   ff->audio.buffer = (uint8_t*)av_malloc(8 * channels * ff->audio.sample_size);
   if (!ff->audio.frame || !ff->audio.codec || !ff->audio.buffer)
   { release_buffers(ff); return 1; }
#if HAVE_CH_LAYOUT
   av_channel_layout_default(&ff->audio.codec->ch_layout, (int)channels);
#else
   ff->audio.codec->channels = channels;
#endif
   for (i = 0; i < 8 * channels; i++)
      if (floating)
         ((float*)ff->audio.buffer)[i] = (i + 1) / 64.0f;
      else
         ((int16_t*)ff->audio.buffer)[i] = (int16_t)i;
   fail_at = 1; realloc_calls = 0;
   ff->audio.frames_in_buffer = 1;
   if (planarize_audio(ff) != ff->audio.buffer || realloc_calls || ff->audio.planar_buf)
      failed = 1;
   ff->audio.frames_in_buffer = 8;
   if (channels == 1)
   {
      if (planarize_audio(ff) != ff->audio.buffer || realloc_calls || ff->audio.planar_buf)
         failed = 1;
      fail_at = 0;
      release_buffers(ff);
      return failed;
   }
   if (encode_audio(ff, false, false) || !ff->encode_failed || ff->audio.planar_buf
         || ff->audio.planar_buf_frames) failed = 1;
   fail_at = 0;
   if (!planarize_audio(ff)) failed = 1;
   else
      for (ch = 0; ch < channels; ch++)
         for (i = 0; i < 8; i++)
         {
            size_t src = i * channels + ch;
            size_t dst = ch * 8 + i;
            if (floating)
            {
               if (((float*)ff->audio.planar_buf)[dst] != ((float*)ff->audio.buffer)[src]) failed = 1;
            }
            else if (((int16_t*)ff->audio.planar_buf)[dst] != ((int16_t*)ff->audio.buffer)[src]) failed = 1;
         }
   release_buffers(ff);
   if (failed) fprintf(stderr, "planar growth/order channels=%u float=%d failed\n", channels, floating);
   return failed;
}
static unsigned fill_calls;
static void fill_three_channels(int16_t *dst, const void *source,
      size_t first, size_t frames)
{
   fill_calls++;
   memcpy(dst, (const int16_t*)source + first * 3, frames * 3 * sizeof(*dst));
}

static int converted_fifo_push(void)
{
   ffmpeg_t ff = {0};
   int16_t input[30], output[30];
   struct record_audio_data block;
   int i, failed;
   ff.params.channels = 3;
   ff.config.audio_enable = true;
   ff.allow_frame_drop = true;
   retro_atomic_store_release_int(&ff.alive, 1);
   if (!retro_spsc_init(&ff.audio_fifo, 64)) return 1;
   if (!retro_eventcount_init(&ff.data))
   {
      retro_spsc_free(&ff.audio_fifo);
      return 1;
   }
   for (i = 0; i < 30; i++) input[i] = (int16_t)(37 * i - 500);
   failed = ffmpeg_push_audio_convert(&ff, 10, 3, fill_three_channels, input)
         != RECORD_CONVERT_HANDLED;
   /* Only four bytes remain. Drop the whole block without calling fill. */
   if (ffmpeg_push_audio_convert(&ff, 2, 3, fill_three_channels, input) != RECORD_CONVERT_HANDLED
         || fill_calls != 1 || ff.audio_frames_in != 12
         || ff.audio_silence_pending != 12 || ff.audio_bytes_dropped != 12)
      failed = 1;
   if (retro_spsc_read(&ff.audio_fifo, output, sizeof(output)) != sizeof(output)
         || memcmp(input, output, sizeof(output))) failed = 1;
   /* The owed silence wraps inside a frame. It must precede the next PCM. */
   if (ffmpeg_push_audio_convert(&ff, 2, 3, fill_three_channels, input) != RECORD_CONVERT_HANDLED
         || fill_calls != 2 || ff.audio_frames_in != 14
         || ff.audio_silence_pending || retro_spsc_read(&ff.audio_fifo, output, 24) != 24
         || memcmp(output + 6, input, 12)) failed = 1;
   for (i = 0; i < 6; i++) if (output[i]) failed = 1;
   /* There are 64 bytes free, but only 44 before the physical wrap. */
   block.frames = 8;
   block.data = input;
   if (ffmpeg_push_audio_convert(&ff, 8, 3, fill_three_channels, input) != RECORD_CONVERT_FALLBACK
         || fill_calls != 2 || !ffmpeg_push_audio_impl(&ff, &block)
         || ff.audio_frames_in != 22 || ff.audio_bytes_dropped != 12
         || retro_spsc_read(&ff.audio_fifo, output, 48) != 48 || memcmp(input, output, 48))
      failed = 1;
   retro_eventcount_free(&ff.data);
   retro_spsc_free(&ff.audio_fifo);
   return failed;
}

static int direct_planar_s16(void)
{
   ffmpeg_t ff = {0};
   const int16_t src[] = {1, 2, 3, 4, 5, 6};
   const int16_t want[] = {1, 4, 2, 5, 3, 6};
   int16_t out[6];
   int failed;
   ff.params.channels = 3;
   ff.audio.buffer = (uint8_t*)out;
   if (!retro_spsc_init(&ff.audio_fifo, 64))
      return 1;
   retro_spsc_write(&ff.audio_fifo, src, sizeof(src));
   failed = ffmpeg_read_planar_s16(&ff, 3)
         || !ffmpeg_read_planar_s16(&ff, 2)
         || memcmp(out, want, sizeof(out)) || ff.audio.planar_buf
         || retro_spsc_read(&ff.audio_fifo, out, sizeof(out));
   /* After 60 bytes the next block wraps after channel two. */
   if (!failed)
   {
      uint8_t pad[48] = {0};
      retro_spsc_write(&ff.audio_fifo, pad, sizeof(pad));
      retro_spsc_read(&ff.audio_fifo, pad, sizeof(pad));
      retro_spsc_write(&ff.audio_fifo, src, sizeof(src));
      memset(out, 0, sizeof(out));
      failed = !ffmpeg_read_planar_s16(&ff, 2)
            || memcmp(out, want, sizeof(out));
   }
   retro_spsc_free(&ff.audio_fifo);
   return failed;
}

static int direct_planar_spans(void)
{
   int16_t input[17 * 8];
   int16_t planes[17 * 8], reference[17 * 8];
   float packed[17 * 8], expected[17 * 8], out[17 * 8];
   unsigned channels, i, split;
   for (i = 0; i < 17 * 8; i++)
      input[i] = (int16_t)(i * 991 - 32768);
   input[1] = 32767;
   for (channels = 2; channels <= 8; channels++)
   {
      unsigned n = 17 * channels;
      convert_s16_to_float(packed, input, n, 1.0f);
      planarize_s16(reference, input, 17, channels);
      planarize_float(expected, packed, 17, channels);
      for (split = 1; split <= n; split++)
      {
         memset(planes, 0, sizeof(planes));
         ffmpeg_planar_s16_span(planes, input, 0, split, 17, channels);
         ffmpeg_planar_s16_span(planes, input + split, split, n - split, 17, channels);
         if (memcmp(planes, reference, n * sizeof(int16_t)))
            return 1;
         memset(out, 0, sizeof(out));
         ffmpeg_planar_float_span(out, input, 0, split, 17, channels);
         ffmpeg_planar_float_span(out, input + split, split, n - split, 17, channels);
         if (memcmp(out, expected, n * sizeof(float)))
            return 1;
      }
   }
   return 0;
}

static int wrapped_float_tail(void)
{
   ffmpeg_t ff = {0};
   AVCodecContext codec = {0};
   uint8_t padding[60] = {0};
   const int16_t input[] = {-32768, 32767, 45, -1, 0, 900};
   float output[6] = {0};
   void *scratch = NULL;
   unsigned i;
   int failed;
   codec.frame_size = 4;
   ff.params.channels = 3;
   ff.audio.codec = &codec;
   ff.audio.buffer = (uint8_t*)output;
   ff.audio.use_float = true;
   if (!retro_spsc_init(&ff.audio_fifo, 64)) return 1;
   retro_spsc_write(&ff.audio_fifo, padding, sizeof(padding));
   retro_spsc_read(&ff.audio_fifo, padding, sizeof(padding));
   retro_spsc_write(&ff.audio_fifo, input, sizeof(input));
   failed = !ffmpeg_audio_fifo_take(&ff, &scratch, 2, false)
         || scratch || ff.audio.frames_in_buffer != 2 || retro_spsc_read_avail(&ff.audio_fifo);
   for (i = 0; i < 6; i++)
      if (output[i] != input[i] / 32768.0f) failed = 1;
   av_free(scratch);
   retro_spsc_free(&ff.audio_fifo);
   return failed;
}

static int wrapped_silence(void)
{
   ffmpeg_t ff = {0};
   uint8_t bytes[60];
   unsigned i;
   int failed;
   ff.params.channels = 3;
   ff.audio_silence_pending = 60;
   if (!retro_spsc_init(&ff.audio_fifo, 64)) return 1;
   memset(bytes, 0x55, sizeof(bytes));
   retro_spsc_write(&ff.audio_fifo, bytes, 60);
   retro_spsc_read(&ff.audio_fifo, bytes, 54);
   ffmpeg_audio_write_silence(&ff);
   failed = ff.audio_silence_pending != 6 ||
         retro_spsc_read(&ff.audio_fifo, bytes, 60) != 60;
   for (i = 0; i < 60; i++)
      if (bytes[i] != (i < 6 ? 0x55 : 0)) failed = 1;
   retro_spsc_free(&ff.audio_fifo);
   return failed;
}

static int silence_tail(unsigned whole_frames, bool oversized)
{
   const char *path = "silence_tail.mkv";
   struct record_params params = {0};
   struct record_audio_data aud = {0};
   struct record_video_data vid = {0};
   AVFormatContext *fmt = NULL;
   AVCodecContext *dec = NULL;
   AVPacket *pkt = NULL;
   AVFrame *frame = NULL;
   ffmpeg_t *ff;
   uint32_t pixels[16 * 16] = {0};
   int16_t *pcm;
   unsigned real_frames, expected, got = 0, i;
   int stream = -1, failed = 1;
   bool finalized;

   params.fps = 60;
   params.samplerate = 48000;
   params.filename = path;
   params.audio_resampler = "sinc";
   params.out_dims = params.fb_dims = VIDEO_SCALE_PACK(16, 16);
   params.channels = 2;
   params.video_record_scale_factor = params.video_stream_scale_factor = 1;
   params.video_record_threads = 1;
   params.aspect_ratio = 1.0f;
   params.preset = RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY;
   params.pix_fmt = FFEMU_PIX_ARGB8888;
   params.video_fifo_frames = 8;
   remove(path);
   ff = (ffmpeg_t*)ffmpeg_new(&params);
   if (!ff) return 1;
   real_frames = oversized ? (unsigned)(ff->audio_fifo.capacity / (2 * sizeof(*pcm))) + 100 : 100;
   pcm = (int16_t*)malloc(real_frames * 2 * sizeof(*pcm));
   if (!pcm)
   {
      ffmpeg_finalize(ff);
      ffmpeg_free(ff);
      goto done;
   }
   for (i = 0; i < real_frames * 2; i++) pcm[i] = (int16_t)(100 + i);
   aud.data = pcm;
   aud.frames = real_frames;
   vid.data = pixels;
   vid.dims = VIDEO_SCALE_PACK(16, 16);
   vid.pitch = 16 * sizeof(uint32_t);
   if (!ffmpeg_push_video(ff, &vid) || !ffmpeg_push_audio(ff, &aud))
   {
      ffmpeg_finalize(ff);
      ffmpeg_free(ff);
      goto done;
   }
   expected = real_frames + whole_frames * ff->audio.codec->frame_size + 123;
   /* Producer-owned debt follows the queued real samples. */
   ff->audio_silence_pending = (expected - real_frames) * 2 * sizeof(int16_t);
   finalized = ffmpeg_finalize(ff);
   ffmpeg_free(ff);
   if (!finalized) goto done;
   pkt = av_packet_alloc();
   frame = av_frame_alloc();
   if (!pkt || !frame || avformat_open_input(&fmt, path, NULL, NULL) < 0
         || avformat_find_stream_info(fmt, NULL) < 0) goto done;
   for (i = 0; i < fmt->nb_streams; i++)
      if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
         stream = (int)i;
   if (stream < 0) goto done;
   dec = avcodec_alloc_context3(avcodec_find_decoder(fmt->streams[stream]->codecpar->codec_id));
   if (!dec || avcodec_parameters_to_context(dec, fmt->streams[stream]->codecpar) < 0
         || avcodec_open2(dec, NULL, NULL) < 0) goto done;
   for (;;)
   {
      bool flushing = av_read_frame(fmt, pkt) < 0;
      if (!flushing && pkt->stream_index != stream)
      {
         av_packet_unref(pkt);
         continue;
      }
      if (avcodec_send_packet(dec, flushing ? NULL : pkt) < 0) goto done;
      av_packet_unref(pkt);
      while (avcodec_receive_frame(dec, frame) == 0)
      {
         if (frame->format != AV_SAMPLE_FMT_S16) goto done;
         for (i = 0; i < (unsigned)frame->nb_samples; i++)
         {
            unsigned ch;
            if (got >= expected) goto done;
            for (ch = 0; ch < 2; ch++)
               if (((int16_t*)frame->data[0])[i * 2 + ch]
                     != (got < real_frames ? pcm[got * 2 + ch] : 0)) goto done;
            got++;
         }
         av_frame_unref(frame);
      }
      if (flushing) break;
   }
   failed = got != expected;
done:
   free(pcm);
   avcodec_free_context(&dec);
   avformat_close_input(&fmt);
   av_packet_free(&pkt);
   av_frame_free(&frame);
   remove(path);
   if (failed) fprintf(stderr, "silence tail whole=%u decoded=%u failed\n", whole_frames, got);
   else printf("[pass] silence tail whole=%u: %u samples, real prefix preserved\n", whole_frames, got);
   return failed;
}
int record_audio_growth_test_run(void)
{
   unsigned stage;
   int failed = 0;
   failed |= silence_tail(0, false);
   failed |= wrapped_silence();
   failed |= direct_planar_s16();
   failed |= direct_planar_spans();
   failed |= wrapped_float_tail();
   failed |= converted_fifo_push();
   failed |= silence_tail(1, false);
   failed |= silence_tail(0, true);
   failed |= direct_float_tail();
   failed |= fixed_downsample_capacity();
   failed |= conversion_growth(1, 2, false);
   for (stage = 1; stage <= 3; stage++)
   {
      failed |= conversion_growth(stage, 4, false);
      if (stage <= 2) failed |= conversion_growth(stage, 1, false);
      failed |= conversion_growth(stage, 3, false);
      failed |= conversion_growth(stage, 6, false);
   }
   failed |= conversion_growth(1, 2, true);
   failed |= planar_growth(1, false);
   failed |= planar_growth(2, false);
   failed |= planar_growth(3, false);
   failed |= planar_growth(6, false);
   failed |= planar_growth(1, true);
   failed |= planar_growth(2, true);
   failed |= planar_growth(3, true);
   failed |= planar_growth(6, true);
   fail_at = 0;
   if (!failed) puts("[pass] audio buffer failures propagate and retries preserve samples");
   return failed;
}
