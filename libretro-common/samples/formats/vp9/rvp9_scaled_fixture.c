/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vpx/vpx_encoder.h>
#include <vpx/vpx_decoder.h>
#include <vpx/vp8cx.h>
#include <vpx/vp8dx.h>

static void put32(FILE *f, unsigned value)
{
   unsigned i;
   for (i = 0; i < 4; i++) fputc((value >> (i * 8)) & 255, f);
}

int main(int argc, char **argv)
{
   vpx_codec_ctx_t encoder, decoder;
   vpx_codec_enc_cfg_t config;
   vpx_image_t *image, *decoded;
   const vpx_codec_cx_pkt_t *packet;
   vpx_codec_iter_t iter, pictures;
   FILE *stream, *reference;
   unsigned frame, plane, x, y, previous_w = 0, changes = 0, scaled_inter = 0, depth;
   unsigned sampling, sx, sy;
   vpx_img_fmt_t format;
   static const unsigned modes[] = {0, 1, 2, 3, 0, 2};
   static const unsigned vertical[] = {0, 2, 1, 3, 0, 1};
   unsigned char header[12] = {'D','K','I','F',0,0,32,0,'V','P','9','0'};
   if (argc != 5) return 1;
   depth = (unsigned)atoi(argv[3]);
   if (depth != 8 && depth != 10 && depth != 12) return 1;
   sampling = (unsigned)atoi(argv[4]);
   if (sampling != 420 && sampling != 422 && sampling != 444 && sampling != 440) return 1;
   sx = sampling == 420 || sampling == 422;
   sy = sampling == 420 || sampling == 440;
   format = sampling == 420 ? VPX_IMG_FMT_I420 : sampling == 422 ? VPX_IMG_FMT_I422
         : sampling == 444 ? VPX_IMG_FMT_I444 : VPX_IMG_FMT_I440;
   if (depth > 8) format = (vpx_img_fmt_t)(format | VPX_IMG_FMT_HIGHBITDEPTH);
   stream = fopen(argv[1], "wb");
   reference = fopen(argv[2], "wb");
   if (!stream || !reference) return 1;
   if (vpx_codec_enc_config_default(vpx_codec_vp9_cx(), &config, 0)) return 1;
   config.g_w = 160; config.g_h = 128;
   config.g_timebase.num = 1; config.g_timebase.den = 24;
   config.g_threads = 1; config.g_lag_in_frames = 0;
   config.kf_mode = VPX_KF_DISABLED;
   config.rc_end_usage = VPX_CBR; config.rc_target_bitrate = 200;
   config.g_profile = (depth == 8 ? 0 : 2) + (sampling != 420);
   config.g_bit_depth = (vpx_bit_depth_t)depth;
   config.g_input_bit_depth = depth;
   if (vpx_codec_enc_init(&encoder, vpx_codec_vp9_cx(), &config,
            depth == 8 ? 0 : VPX_CODEC_USE_HIGHBITDEPTH)
         || vpx_codec_dec_init(&decoder, vpx_codec_vp9_dx(), NULL, 0)) return 1;
   if (vpx_codec_control(&encoder, VP8E_SET_CPUUSED, 4)) return 1;
   image = vpx_img_alloc(NULL, format, 160, 128, 32);
   if (!image) return 1;
   fwrite(header, 1, sizeof(header), stream);
   fputc(160, stream); fputc(0, stream); fputc(128, stream); fputc(0, stream);
   put32(stream, 24); put32(stream, 1); put32(stream, 24); put32(stream, 0);
   for (frame = 0; frame < 24; frame++)
   {
      vpx_scaling_mode_t scale;
      scale.h_scaling_mode = (VPX_SCALING_MODE)modes[frame / 4];
      scale.v_scaling_mode = (VPX_SCALING_MODE)vertical[frame / 4];
      if (vpx_codec_control(&encoder, VP8E_SET_SCALEMODE, &scale)) return 1;
      for (plane = 0; plane < 3; plane++)
         for (y = 0; y < (128u >> (plane ? sy : 0)); y++)
            for (x = 0; x < (160u >> (plane ? sx : 0)); x++)
            {
               unsigned value = ((x * 11 + y * 7 + frame * 9 + plane * 63)
                     ^ ((x + frame) * y)) & 255;
               if (depth == 8) image->planes[plane][y * image->stride[plane] + x] = value;
               else ((unsigned short*)(image->planes[plane] + y * image->stride[plane]))[x]
                     = (unsigned short)(value << (depth - 8));
            }
      if (vpx_codec_encode(&encoder, image, frame, 1, 0, VPX_DL_REALTIME)) return 1;
      iter = NULL;
      while ((packet = vpx_codec_get_cx_data(&encoder, &iter)) != NULL)
      {
         if (packet->kind != VPX_CODEC_CX_FRAME_PKT) continue;
         put32(stream, (unsigned)packet->data.frame.sz);
         put32(stream, frame); put32(stream, 0);
         fwrite(packet->data.frame.buf, 1, packet->data.frame.sz, stream);
         if (vpx_codec_decode(&decoder, packet->data.frame.buf,
                  (unsigned)packet->data.frame.sz, NULL, 0)) return 1;
         pictures = NULL;
         while ((decoded = vpx_codec_get_frame(&decoder, &pictures)) != NULL)
         {
            if (previous_w && previous_w != decoded->d_w)
            {
               changes++;
               if (!(packet->data.frame.flags & VPX_FRAME_IS_KEY)) scaled_inter++;
            }
            previous_w = decoded->d_w;
            for (plane = 0; plane < 3; plane++)
               for (y = 0; y < (plane ? (decoded->d_h + sy) >> sy : decoded->d_h); y++)
               {
                  const unsigned char *row = decoded->planes[plane] + y * decoded->stride[plane];
                  unsigned width = plane ? (decoded->d_w + sx) >> sx : decoded->d_w;
                  if (depth == 8) fwrite(row, 1, width, reference);
                  else
                     for (x = 0; x < width; x++)
                     {
                        unsigned value = ((const unsigned short*)row)[x];
                        fputc(value & 255, reference); fputc(value >> 8, reference);
                     }
               }
         }
      }
   }
   vpx_img_free(image);
   vpx_codec_destroy(&encoder); vpx_codec_destroy(&decoder);
   if (fclose(stream) || fclose(reference) || changes < 3 || scaled_inter < 3) return 1;
   printf("VP9 scaling fixture: %u geometry changes, %u-bit\n", changes, depth);
   return 0;
}
