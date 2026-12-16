/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <formats/rwebm_video.h>
#include <formats/rmp4_video.h>

int main(int argc, char **argv)
{
   FILE *input = NULL, *reference = NULL;
   uint8_t *data = NULL;
   rwebm_video_stream_t *webm = NULL;
   rmp4_video_stream_t *mp4 = NULL;
   const uint32_t *pixels;
   unsigned width, height, count = 0, i;
   long length;
   int duration, result = 1;
   if (argc != 4) goto done;
   input = fopen(argv[1], "rb");
   reference = fopen(argv[2], "rb");
   if (!input || !reference || fseek(input, 0, SEEK_END)) goto done;
   length = ftell(input);
   if (length <= 0 || fseek(input, 0, SEEK_SET)) goto done;
   data = (uint8_t*)malloc((size_t)length);
   if (!data || fread(data, 1, (size_t)length, input) != (size_t)length) goto done;
   if (atoi(argv[3]))
   {
      mp4 = rmp4_video_stream_open(data, (size_t)length);
      if (!mp4) goto done;
      rmp4_video_stream_get_info(mp4, &width, &height, NULL, NULL);
   }
   else
   {
      webm = rwebm_video_stream_open(data, (size_t)length);
      if (!webm) goto done;
      rwebm_video_stream_get_info(webm, &width, &height, NULL, NULL);
   }
   if (width != 64 || height != 64) goto done;
   while ((pixels = mp4 ? rmp4_video_stream_next(mp4, &duration)
            : rwebm_video_stream_next(webm, &duration)) != NULL)
   {
      const uint8_t *actual = (const uint8_t*)pixels;
      unsigned difference = 0;
      if (++count > 4 || duration <= 0) goto done;
      for (i = 0; i < width * height * 4; i++)
      {
         int expected = fgetc(reference);
         unsigned delta = expected < 0 ? 255u : (unsigned)abs((int)actual[i] - expected);
         difference += delta;
         /* Fixed-point conversion and depth reduction differ from swscale. */
         if (expected < 0 || delta > 6)
         {
            fprintf(stderr, "pixel byte %u: actual %u, expected %d\n",
                  i, actual[i], expected);
            goto done;
         }
      }
      if (difference >= width * height * 4 * 2) goto done;
   }
   if (count != 4 || fgetc(reference) != EOF) goto done;
   result = 0;
done:
   if (result) fprintf(stderr, "VP9 container RGB comparison failed at frame %u\n", count);
   rwebm_video_stream_close(webm);
   rmp4_video_stream_close(mp4);
   free(data);
   if (input) fclose(input);
   if (reference) fclose(reference);
   return result;
}
