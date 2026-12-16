/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Dump decoded planes for check_tiles.py's independent pixel comparison. */
#include <stdio.h>
#include <stdlib.h>
#include <formats/rmp4.h>
#include <formats/rh265.h>
#ifdef HAVE_THREADS
#include <rthreads/tpool.h>
#endif

static int write_picture(rh265_video *v, FILE *out)
{
   int c, bytes = rh265_video_bit_depth(v) > 8 ? 2 : 1;
   for (c = 0; c < 3; c++)
   {
      int stride, w, h, y;
      const uint8_t *p = rh265_video_plane(v, c, &stride, &w, &h);
      if (!p) return -1;
      for (y = 0; y < h; y++)
         if (fwrite(p + (size_t)y * stride * bytes, bytes, w, out) != (size_t)w)
            return -1;
   }
   return 0;
}

int main(int argc, char **argv)
{
   FILE *in = NULL, *out = NULL;
   uint8_t *data = NULL;
   long size;
   rmp4_t *mp4 = NULL;
   rh265_video *v = NULL;
   const rmp4_track *track = NULL;
   rmp4_packet packet;
   int i, index = -1, r, frames = 0, rc = 1;
#ifdef HAVE_THREADS
   void *pool = NULL;
#endif
   if (argc != 4) return 2;
   in = fopen(argv[1], "rb");
   if (!in || fseek(in, 0, SEEK_END)) goto done;
   size = ftell(in);
   if (size <= 0 || fseek(in, 0, SEEK_SET)) goto done;
   data = (uint8_t*)malloc((size_t)size);
   if (!data || fread(data, 1, (size_t)size, in) != (size_t)size) goto done;
   mp4 = rmp4_open_memory(data, (size_t)size);
   if (!mp4) goto done;
   for (i = 0; i < rmp4_num_tracks(mp4); i++)
      if (rmp4_get_track(mp4, i)->type == RMP4_TRACK_VIDEO)
      {
         index = i;
         track = rmp4_get_track(mp4, i);
         break;
      }
   v = rh265_video_open();
   if (!track || !v) goto done;
   if (atoi(argv[3]) > 1)
   {
      rh265_video_set_contexts(v, 4);
#ifdef HAVE_THREADS
      pool = tpool_create_with_stack_size(3, 512 * 1024);
      if (!pool) goto done;
      rh265_video_set_thread_pool(v, pool, 3);
#endif
   }
   if (rh265_video_set_extradata(v, track->codec_private,
            track->codec_private_size)) goto done;
   out = fopen(argv[2], "wb");
   if (!out) goto done;
   while ((r = rmp4_read_packet(mp4, &packet)) == 1)
   {
      if (packet.track != index) continue;
      r = rh265_video_decode(v, packet.data, packet.size);
      if (r < 0) goto done;
      if (r == 1)
      {
         if (write_picture(v, out)) goto done;
         frames++;
      }
   }
   if (r < 0) goto done;
   while (rh265_video_drain(v) == 0)
   {
      if (write_picture(v, out)) goto done;
      frames++;
   }
   if (frames != 3 || rh265_video_ref_wait_misses()) goto done;
   rc = 0;
done:
   if (out && fclose(out)) rc = 1;
   if (v) rh265_video_close(v);
#ifdef HAVE_THREADS
   if (pool) tpool_destroy((tpool_t*)pool);
#endif
   if (mp4) rmp4_close(mp4);
   free(data);
   if (in) fclose(in);
   if (rc) fprintf(stderr, "Tile decode failed (%d pictures)\n", frames);
   return rc;
}
