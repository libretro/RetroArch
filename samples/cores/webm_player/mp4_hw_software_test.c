/* SPDX-License-Identifier: MIT */
/* A hardware decoder that gives up: the movie goes on in software from
 * the picture that is next, every picture as software alone shows it, and
 * nothing else is put up in between. */
#ifndef HAVE_RMP4
#include <stdio.h>
int main(void)
{
   puts("MP4 hardware to software: SKIP (MP4 disabled)");
   return 0;
}
#else
#define main vp9_webm_reference_main
#include "webm_vp9_hw_test.c"
#undef main
#include <formats/rh265_hw.h>

#define MOVIE_MAX 64

static int fail_at;              /* the picture the backend fails on      */
static int fail_output;          /* or the one it will not hand out       */
static int nth, nout;
static unsigned image_serial;
static uint32_t shown_hash[MOVIE_MAX + 1];
static int recording, compared, wrong, hw_shown, blank, dupes;
static unsigned backend_open, backend_close;

static uint32_t hash_fb(const void *data)
{
   const uint8_t *p = (const uint8_t*)data;
   uint32_t h = 2166136261u;
   size_t i;
   for (i = 0; i < 64 * 48 * 4; i++)
      if ((i & 3) != 3)
         h = (h ^ p[i]) * 16777619u;
   return h;
}

static void movie_video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   int64_t n = media_player.vshown;
   CHECK(w == 64 && h == 48);
   if (!data)
   {
      dupes++;
      return;
   }
   CHECK(pitch == 64 * 4 && n <= MOVIE_MAX);
   if (n < 1 || n > MOVIE_MAX)
   {
      blank++;
      return;
   }
   if (recording)
      shown_hash[n] = hash_fb(data);
   else
   {
      compared++;
      if (shown_hash[n] != hash_fb(data))
         wrong++;
   }
}

static bool movie_sink(void *user, const video_hw_frame_t *frame)
{
   (void)user;
   if (!frame)
      return !recording;
   hw_shown++;
   video_hw_frame_abandon(frame);
   return true;
}

static void image_abandon(void *owner, uint64_t done, uint64_t value)
{
   (void)owner; (void)done; (void)value;
}

static int image_output(video_hw_frame_t *out)
{
   if (fail_output && ++nout >= fail_output)
      return -1;
   memset(out, 0, sizeof(*out));
   out->image   = ++image_serial;
   out->width   = 64;
   out->height  = 48;
   out->pixfmt  = IMAGE_PIXFMT_NV12;
   out->api     = VIDEO_HW_API_VULKAN;
   out->abandon = image_abandon;
   return 0;
}

static int image_decode(void)
{
   return fail_at && ++nth >= fail_at ? -1 : 0;
}

/* H.264 */
static void *h264_open(void *user, const rh264_hw_sps_t *sps, unsigned slots)
{
   (void)user; (void)sps; (void)slots;
   backend_open++;
   return &backend_open;
}
static int h264_decode(void *dec, const rh264_hw_pic_t *pic)
{
   (void)dec; (void)pic;
   return image_decode();
}
static int h264_output(void *dec, unsigned slot, video_hw_frame_t *out)
{
   (void)dec; (void)slot;
   return image_output(out);
}
static void h264_close(void *dec) { (void)dec; backend_close++; }
static const rh264_hw_ops_t h264_ops = {
   NULL, h264_open, h264_decode, h264_output, h264_close, NULL,
   0
};

/* VP9 */
static int movie_vp9_decode(void *owner, const uint8_t *packet, size_t size,
      const rvp9_hw_picture_t *picture)
{
   (void)owner; (void)packet; (void)size; (void)picture;
   return image_decode();
}
static int movie_vp9_output(void *owner, unsigned slot, video_hw_frame_t *out)
{
   (void)owner; (void)slot;
   return image_output(out);
}
static bool movie_vp9_open(void *user, const rvp9_hdr *header,
      unsigned slots, rvp9_hw_ops_t *ops)
{
   (void)user; (void)header; (void)slots;
   backend_open++;
   ops->decoder = &backend_open;
   ops->decode  = movie_vp9_decode;
   ops->output  = movie_vp9_output;
   return true;
}
static void movie_vp9_close(rvp9_hw_ops_t *ops) { (void)ops; backend_close++; }
static const rvp9_hw_backend_t vp9_ops = {
   NULL, movie_vp9_open, movie_vp9_close, false, NULL, NULL, NULL, NULL
};

/* HEVC */
static int hevc_decode(void *dec, const rh265_video_params_t *params,
      const rh265_access_unit_t *au, const rh265_nal_t *slices,
      const rh265_hw_picture_t *picture)
{
   (void)dec; (void)params; (void)au; (void)slices; (void)picture;
   return image_decode();
}
static int hevc_output(void *dec, unsigned slot, video_hw_frame_t *out)
{
   (void)dec; (void)slot;
   return image_output(out);
}
static bool hevc_open(void *user, const rh265_video *source,
      const rh265_video_params_t *params, unsigned slots, rh265_hw_ops_t *ops)
{
   (void)user; (void)source; (void)params; (void)slots;
   backend_open++;
   ops->decoder = &backend_open;
   ops->decode  = hevc_decode;
   ops->output  = hevc_output;
   return true;
}
static void hevc_close(rh265_hw_ops_t *ops) { (void)ops; backend_close++; }
static const rh265_hw_backend_t hevc_ops = { NULL, hevc_open, hevc_close };

/* Play a movie through; returns how many pictures were passed. */
static int64_t play(const char *path, int64_t seek_ns)
{
   struct retro_game_info game;
   int i;
   int64_t last = 0;
   memset(&game, 0, sizeof(game));
   game.path = path;
   nth = nout = compared = wrong = hw_shown = blank = dupes = 0;
   backend_open = backend_close = 0;
   CHECK(media_set_video_hw_refresh(movie_sink, NULL));
   CHECK(retro_load_game(&game));
   if (!media_player.mp4vs)
   {
      CHECK(!"the fixture opens");
      return 0;
   }
   media_video_hw_ready();
   CHECK(media_player.hw_video == !recording);
   for (i = 0; i < 400 && !media_player.eof; i++)
   {
      if (i == 5 && seek_ns >= 0)
         media_seek(&media_player, seek_ns);
      retro_run();
      last = media_player.vshown;
   }
   CHECK(media_player.eof);
   CHECK(media_player.hw_video == (!recording && !fail_at && !fail_output));
   retro_unload_game();
   CHECK(backend_open == backend_close);
   return last;
}

static void movie(const char *path)
{
   int64_t total;
   int n;
   recording = 1;
   fail_at   = fail_output = 0;
   memset(shown_hash, 0, sizeof(shown_hash));
   total     = play(path, -1);
   recording = 0;
   CHECK(total == 24 && !blank);

   CHECK(play(path, -1) == total && hw_shown >= 23 && !compared);
   for (n = 1; n <= 24; n++)
   {
      fail_at = n;
      CHECK(play(path, -1) == total);
      CHECK(!wrong && !blank && compared + hw_shown >= 21);
      CHECK(backend_open == 1);
   }
   fail_at = 0;
   for (n = 1; n <= 22; n += 3)
   {
      fail_output = n;
      CHECK(play(path, -1) == total);
      CHECK(!wrong && !blank && compared + hw_shown >= 21);
   }
   fail_output = 0;
   /* while it seeks: that starts at the key frame before, and here the
    * backend gives up two pictures on */
   fail_at = 8;
   CHECK(play(path, 1000000000) == total);
   CHECK(!wrong && !blank && compared >= 8);
   fail_at = 0;
}

int main(void)
{
   retro_set_environment(env);
   retro_set_video_refresh(movie_video);
   retro_set_input_poll(poll);
   retro_set_input_state(input);
   retro_set_audio_sample_batch(audio);
   retro_init();
   rh264_set_hw_backend(&h264_ops);
   movie("fixtures/h264-open-gop.mp4");
   rh264_set_hw_backend(NULL);
   rvp9_set_hw_backend(&vp9_ops);
   movie("fixtures/vp9-prefetch.mp4");
   rvp9_set_hw_backend(NULL);
   rh265_set_hw_backend(&hevc_ops);
   movie("fixtures/hevc-open-gop.mp4");
   rh265_set_hw_backend(NULL);
   retro_deinit();
   puts("MP4 hardware to software checks finished");
   return failures ? 1 : 0;
}
#endif
