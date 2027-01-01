/* Pitched input and direct recording slots. */
#define record_ffmpeg video_stride_driver
#include "../../../record/drivers/record_ffmpeg.c"
#undef record_ffmpeg

static int direct_rotation_test(void)
{
   ffmpeg_t ff = {0};
   AVFrame frame = {0};
   struct record_video_data vid = {0};
   uint8_t src[32], dst[3 * 32];
   unsigned bpp, rot, i;
   static const unsigned expected[3][6] = {
      {2,5,1,4,0,3}, {5,4,3,2,1,0}, {3,0,4,1,5,2}
   };
   ff.video.conv_frame = &frame;
   frame.data[0] = dst;
   if (!(frame.buf[0] = av_buffer_alloc(1)))
      return 1;
   vid.dims = ff.params.fb_dims = VIDEO_SCALE_PACK(3, 2);
   vid.data = src + 16;
   vid.pitch = -16;
   for (bpp = 3; bpp <= 4; bpp++)
   {
      ff.video.pix_size = bpp;
      ff.video.pix_fmt = ff.video.in_pix_fmt =
            bpp == 3 ? AV_PIX_FMT_BGR24 : AV_PIX_FMT_RGB32;
      for (i = 0; i < 6; i++)
         memset(src + (1 - i / 3) * 16 + i % 3 * bpp, i + 1, bpp);
      for (rot = 1; rot <= 3; rot++)
      {
         ff.params.rotation = rot;
         ff.params.out_dims = rot == 2 ? vid.dims : VIDEO_SCALE_PACK(2, 3);
         /* Rows further apart than the picture is wide */
         frame.linesize[0] = 32;
         memset(dst, 0, sizeof(dst));
         ffmpeg_prepare_video_frame(&ff, &vid);
         if (ff.video_rot_buf)
         {
            av_free(ff.video_rot_buf);
            return 1;
         }
         for (i = 0; i < 6 * bpp; i++)
            if (dst[i / bpp / VIDEO_SCALE_W(ff.params.out_dims) * 32
                  + i % (VIDEO_SCALE_W(ff.params.out_dims) * bpp)]
                  != expected[rot - 1][i / bpp] + 1)
               return 1;
      }
   }
   av_buffer_unref(&frame.buf[0]);
   return 0;
}

/* Cross two strip boundaries, including a partial final strip. */
static int rotation_strips_test(void)
{
   uint8_t src[65 * 9], dst[65 * 8];
   unsigned rot, bpp, x, y;
   for (bpp = 2; bpp <= 4; bpp++)
      for (rot = 1; rot <= 3; rot++)
      {
         for (y = 0; y < 65; y++)
            for (x = 0; x < 2; x++)
               memset(src + (64 - y) * 9 + x * bpp, y * 2 + x, bpp);
         ffmpeg_rotate_frame(dst, (rot == 2 ? 2 : 65) * bpp, src + 64 * 9, 2, 65, -9, bpp, rot);
         for (y = 0; y < 65; y++)
            for (x = 0; x < 2; x++)
            {
               unsigned pos = rot == 1 ? (1 - x) * 65 + y
                     : rot == 2 ? 129 - (y * 2 + x) : x * 65 + 64 - y;
               if (memcmp(dst + pos * bpp, src + (64 - y) * 9 + x * bpp, bpp))
                  return 1;
            }
      }
   return 0;
}

static bool counted_read(void *data, uint8_t *dst, bool idle, bool *bottom_up)
{
   unsigned *calls = (unsigned*)data;
   *bottom_up = true;
   memset(dst, ++*calls, 24);
   return !idle;
}

static int readback_slots_test(void)
{
   ffmpeg_t *ff = (ffmpeg_t*)calloc(1, sizeof(*ff));
   struct ff_video_attr attr;
   unsigned calls = 0, i;
   unsigned dims = VIDEO_SCALE_PACK(3, 2);
   uint8_t slots[3 * 128];
   bool ok = true;
   if (!ff)
      return 1;
   if (!retro_spsc_init(&ff->attr_fifo, 3 * sizeof(attr)))
   {
      free(ff);
      return 1;
   }
   if (!retro_eventcount_init(&ff->data))
   {
      retro_spsc_free(&ff->attr_fifo);
      free(ff);
      return 1;
   }
   retro_atomic_int_init(&ff->alive, 1);
   ff->video_slots = slots;
   ff->video_stride = 128;
   ff->video_fifo_frames = 3;
   ff->video.pix_size = 4;
   ff->video.frame_drop_ratio = 2;
   ff->allow_frame_drop = true;
   ff->params.rotation = 2;
   /* A pending read retains both the slot and the drop phase. */
   if (!ffmpeg_push_video_readback(ff, dims, &calls, counted_read, true)
         || calls != 1 || ff->video_slot || ff->video.frame_drop_count
         || retro_spsc_read_avail(&ff->attr_fifo))
      ok = false;
   for (i = 0; i < 8; i++)
      if (!ffmpeg_push_video_readback(ff, dims, &calls, counted_read, false))
         ok = false;
   /* Three reads, four decimated frames and one full-queue drop. */
   if (calls != 4 || ff->video_frames_in != 4 || ff->video_frames_dropped != 1)
      ok = false;
   for (i = 0; i < 3; i++)
      if (retro_spsc_read(&ff->attr_fifo, &attr, sizeof(attr)) != sizeof(attr)
            || attr.vid.data != slots + 128 * i + 12 || attr.vid.pitch != -12
            || slots[128 * i] != i + 2)
         ok = false;
   if (!ffmpeg_push_video_readback(ff, dims, &calls, counted_read, false)
         || retro_spsc_read(&ff->attr_fifo, &attr, sizeof(attr)) != sizeof(attr)
         || attr.pts_skip != 1 || calls != 5 || slots[0] != 5)
      ok = false;
   retro_eventcount_free(&ff->data);
   retro_spsc_free(&ff->attr_fifo);
   free(ff);
   if (!ok)
      fprintf(stderr, "direct slot readback or drop accounting failed\n");
   return !ok;
}

/* An odd picture in a frame rounded up to even, without the scaler, and
 * one that is to be scaled, with it */
static int direct_yuv_test(void)
{
   static uint32_t src[8 * 8];
   static uint8_t y[8 * 8], u[8 * 8], v[8 * 8];
   ffmpeg_t *ff = (ffmpeg_t*)calloc(1, sizeof(*ff));
   AVFrame *frame = av_frame_alloc();
   struct record_video_data vid = {0};
   unsigned i;
   int failed = 1;
   if (!ff || !frame)
      goto done;
   for (i = 0; i < 64; i++)
      src[i] = 0xffffffffu;
   frame->data[0]       = y;
   frame->data[1]       = u;
   frame->data[2]       = v;
   frame->linesize[0]   = frame->linesize[1] = frame->linesize[2] = 8;
   ff->video.conv_frame = frame;
   ff->video.pix_size   = 4;
   ff->video.pix_fmt    = AV_PIX_FMT_YUV420P;
   ff->video.in_pix_fmt = AV_PIX_FMT_RGB32;
   ff->video.use_sws    = ff->video.direct_yuv = true;
   ff->params.out_dims  = VIDEO_SCALE_PACK(6, 4);
   vid.data             = src + 2 * 8;
   vid.dims             = VIDEO_SCALE_PACK(5, 3);
   vid.pitch            = -32;
   ffmpeg_scale_input(ff, &vid);
   for (i = 0; i < 64; i++)
   {
      unsigned px = i % 8, py = i / 8;
      if (     y[i] != (px < 5 && py < 3 ? 235 : 0)
            || u[i] != (px < 3 && py < 2 ? 128 : 0)
            || v[i] != (px < 3 && py < 2 ? 128 : 0))
         goto done;
   }
   if (ff->video.sws)
      goto done;
   /* Twice the size, from 16 bits */
   ff->params.out_dims  = VIDEO_SCALE_PACK(8, 8);
   ff->video.pix_size   = 2;
   ff->video.in_pix_fmt = AV_PIX_FMT_RGB565;
   vid.data             = src;
   vid.dims             = VIDEO_SCALE_PACK(4, 4);
   vid.pitch            = 8;
   ffmpeg_scale_input(ff, &vid);
   for (i = 0; i < 64; i++)
      if (y[i] != 235 || (i % 8 < 4 && i < 32 && (u[i] != 128 || v[i] != 128)))
         goto done;
   if (ff->video.sws)
      goto done;
   ff->video.pix_size   = 4;
   ff->video.in_pix_fmt = AV_PIX_FMT_RGB32;
   vid.data             = src + 2 * 8;
   vid.dims             = VIDEO_SCALE_PACK(5, 3);
   vid.pitch            = -32;
   ffmpeg_scale_input(ff, &vid);
   if (!ff->video.sws || y[63] < 230)
      goto done;
   failed = 0;
done:
   if (ff)
      sws_freeContext(ff->video.sws);
   av_frame_free(&frame);
   free(ff);
   if (failed)
      fprintf(stderr, "direct YUV conversion failed\n");
   return failed;
}

/* A repeat before there is any picture is black, whatever the format;
 * and a GIF of a still picture stays still. */
static int first_frames_test(void)
{
   static const unsigned presets[] = {
      RECORD_CONFIG_TYPE_RECORDING_LOW_QUALITY,
      RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY,
      RECORD_CONFIG_TYPE_RECORDING_GIF
   };
   uint32_t px[32 * 32];
   unsigned i, k;
   for (i = 0; i < 32 * 32; i++)
      px[i] = i * 0x01050301u;
   for (k = 0; k < 3; k++)
   {
      struct record_params params = {0};
      struct record_video_data vid = {0};
      ffmpeg_t *ff;
      int failed = 0;
      params.fps        = 60;
      params.samplerate = 48000;
      params.filename   = "first_frames.mkv";
      params.audio_resampler = "sinc";
      params.out_dims   = params.fb_dims = VIDEO_SCALE_PACK(32, 32);
      params.channels   = 2;
      params.video_record_scale_factor = params.video_stream_scale_factor = 1;
      params.aspect_ratio = 1.0f;
      params.preset     = presets[k];
      params.pix_fmt    = FFEMU_PIX_ARGB8888;
      params.video_fifo_frames = 8;
      if (!(ff = (ffmpeg_t*)ffmpeg_new(&params)))
         return 1;
      vid.is_dupe = true;
      ffmpeg_prepare_video_frame(ff, &vid);
      for (i = 0; i < 32; i++)
      {
         AVFrame *f = ff->video.conv_frame;
         if (ff->video.direct_yuv)
         {
            if (f->data[0][i] > 16 || f->data[1][i / 2] != 128
                  || f->data[2][15 * f->linesize[2] + i / 2] != 128)
               failed = 1;
         }
         else if (f->data[0][i])
            failed = 1;
      }
      vid.is_dupe = false;
      vid.data    = px;
      vid.dims    = params.fb_dims;
      vid.pitch   = 32 * 4;
      if (presets[k] == RECORD_CONFIG_TYPE_RECORDING_GIF)
      {
         uint8_t first[32 * 32];
         ffmpeg_prepare_video_frame(ff, &vid);
         for (i = 0; i < 32; i++)
            memcpy(first + i * 32, ff->video.conv_frame->data[0]
                  + i * ff->video.conv_frame->linesize[0], 32);
         ffmpeg_prepare_video_frame(ff, &vid);
         for (i = 0; i < 32; i++)
            if (memcmp(first + i * 32, ff->video.conv_frame->data[0]
                  + i * ff->video.conv_frame->linesize[0], 32))
               failed = 1;
         if (ff->video.sws)
            failed = 1;
      }
      ffmpeg_finalize(ff);
      ffmpeg_free(ff);
      remove("first_frames.mkv");
      if (failed)
      {
         fprintf(stderr, "first frames, preset %u: wrong\n", presets[k]);
         return 1;
      }
   }
   return 0;
}

int record_video_stride_test_run(void)
{
   unsigned negative, padded, rows, offset;
   static const unsigned offsets[] = {0, 1, 19, 12};
   unsigned cases = 0;
   if (first_frames_test() || direct_yuv_test() || direct_rotation_test() || rotation_strips_test() || readback_slots_test())
      return 1;
   for (negative = 0; negative < 2; negative++)
      for (padded = 0; padded < 2; padded++)
         for (rows = 1; rows <= 4; rows += 3)
            for (offset = 0; offset < sizeof(offsets) / sizeof(offsets[0]); offset++)
            {
               uint8_t input[64], original[64], expected[80], actual[80];
               const uint8_t *source;
               unsigned y, x, stride = padded ? 16 : 12;
               memset(input, 0xa5, sizeof(input));
               memset(expected, 0x55, sizeof(expected));
               memset(actual, 0x55, sizeof(actual));
               for (y = 0; y < rows; y++)
                  for (x = 0; x < 12; x++)
                  {
                     unsigned physical = negative ? rows - 1 - y : y;
                     input[physical * stride + x] = expected[offsets[offset] + y * 12 + x]
                           = (uint8_t)(y * 17 + x);
                  }
               memcpy(original, input, sizeof(input));
               source = input + (negative ? (rows - 1) * stride : 0);
               ffmpeg_video_pack(actual + offsets[offset], source,
                     negative ? -(ptrdiff_t)stride : (ptrdiff_t)stride, rows, 12);
               if (memcmp(actual, expected, sizeof(actual)) || memcmp(input, original, sizeof(input)))
                  return 1;
               cases++;
            }
   printf("[pass] %u signed-stride slot cases and readback admission\n", cases);
   return 0;
}
