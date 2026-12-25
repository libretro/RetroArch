/* The production row packer at contiguous and split ring boundaries. */
#define record_ffmpeg video_stride_driver
#include "../../../record/drivers/record_ffmpeg.c"
#undef record_ffmpeg

static int direct_rotation_test(void)
{
   ffmpeg_t ff = {0};
   AVFrame frame = {0};
   struct record_video_data vid = {0};
   uint8_t src[32], dst[24];
   unsigned bpp, rot, i;
   static const unsigned expected[3][6] = {
      {2,5,1,4,0,3}, {5,4,3,2,1,0}, {3,0,4,1,5,2}
   };
   ff.video.conv_frame = &frame;
   frame.data[0] = dst;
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
         frame.linesize[0] = VIDEO_SCALE_W(ff.params.out_dims) * bpp;
         memset(dst, 0, sizeof(dst));
         ffmpeg_prepare_video_frame(&ff, &vid);
         if (ff.video_rot_buf)
         {
            av_free(ff.video_rot_buf);
            return 1;
         }
         for (i = 0; i < 6 * bpp; i++)
            if (dst[i] != expected[rot - 1][i / bpp] + 1)
               return 1;
      }
   }
   return 0;
}

int record_video_stride_test_run(void)
{
   unsigned mirrored, negative, padded, rows, offset;
   static const unsigned tail_bytes[] = {0, 1, 19, 12};
   unsigned cases = 0;
   if (direct_rotation_test())
      return 1;
   for (mirrored = 0; mirrored < 2; mirrored++)
      for (negative = 0; negative < 2; negative++)
         for (padded = 0; padded < 2; padded++)
            for (rows = 1; rows <= 4; rows += 3)
               for (offset = 0; offset < sizeof(tail_bytes) / sizeof(tail_bytes[0]); offset++)
               {
                  ffmpeg_t *ff = (ffmpeg_t*)calloc(1, sizeof(*ff));
                  uint8_t input[64], original[64], expected[48], actual[48];
                  uint8_t *padding;
                  const uint8_t *source;
                  size_t advance;
                  unsigned y, x, stride = padded ? 16 : 12;
                  bool ok;
                  if (!ff)
                     return 1;
                  ok = mirrored ? retro_spsc_init_mirrored(&ff->video_fifo, 64)
                     : retro_spsc_init(&ff->video_fifo, 64);
                  if (!ok) { free(ff); return 1; }
                  advance = offset == 0 ? 0 : ff->video_fifo.capacity - tail_bytes[offset];
                  padding = (uint8_t*)calloc(ff->video_fifo.capacity, 1);
                  if (!padding) { retro_spsc_free(&ff->video_fifo); free(ff); return 1; }
                  retro_spsc_write(&ff->video_fifo, padding, advance);
                  retro_spsc_read(&ff->video_fifo, padding, advance);
                  free(padding);
                  memset(input, 0xa5, sizeof(input));
                  for (y = 0; y < rows; y++)
                     for (x = 0; x < 12; x++)
                     {
                        unsigned physical = negative ? rows - 1 - y : y;
                        input[physical * stride + x] = expected[y * 12 + x] = (uint8_t)(y * 17 + x);
                     }
                  memcpy(original, input, sizeof(input));
                  source = input + (negative ? (rows - 1) * stride : 0);
                  ffmpeg_video_fifo_write(ff, source,
                        negative ? -(ptrdiff_t)stride : (ptrdiff_t)stride, rows, 12);
                  ok = retro_spsc_read_avail(&ff->video_fifo) == rows * 12;
                  retro_spsc_read(&ff->video_fifo, actual, rows * 12);
                  ok = ok && !memcmp(actual, expected, rows * 12)
                     && !memcmp(input, original, sizeof(input));
                  retro_spsc_free(&ff->video_fifo);
                  free(ff);
                  if (!ok)
                  {
                     fprintf(stderr, "stride case failed: mirrored=%u negative=%u padded=%u rows=%u offset=%u\n",
                           mirrored, negative, padded, rows, offset);
                     return 1;
                  }
                  cases++;
               }
   printf("[pass] %u signed-stride ring boundary cases\n", cases);
   return 0;
}
