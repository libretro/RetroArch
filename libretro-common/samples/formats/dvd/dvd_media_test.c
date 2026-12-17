/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <retro_posix_source.h>
#include <stdio.h>
#include <stdlib.h>
#include <retro_atomic.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif
static void *tracked;
static retro_atomic_int_t retired;
static void tracked_free(void *p)
{
   if (p == tracked)
      retro_atomic_store_release_int(&retired, 1);
   free(p);
}
#define free tracked_free
#include "../../../media/dvd_media.c"
#undef free
static unsigned failures, pictures, messages;
static const void *last_picture;
static size_t last_pitch;
static size_t samples;
static bool start_button, refuse_audio;
static bool reject_format;
static unsigned published_rate;
static float published_aspect;
#define CHECK(c)                                                               \
   do                                                                          \
   {                                                                           \
      if (!(c))                                                                \
      {                                                                        \
         fprintf(stderr, "line %u: %s\n", (unsigned)__LINE__, #c);             \
         failures++;                                                           \
      }                                                                        \
   } while (0)
static void pause_test_thread(void)
{
#ifdef _WIN32
   Sleep(1);
#else
   struct timespec delay;
   delay.tv_sec = 0;
   delay.tv_nsec = 1000000;
   nanosleep(&delay, NULL);
#endif
}
static bool environment(unsigned cmd, void *data)
{
   if (cmd == RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO)
   {
      const struct retro_system_av_info *info =
          (const struct retro_system_av_info *)data;
      published_rate = (unsigned)info->timing.sample_rate;
      published_aspect = info->geometry.aspect_ratio;
   }
   if (cmd == RETRO_ENVIRONMENT_SET_GEOMETRY)
      published_aspect =
          ((const struct retro_game_geometry *)data)->aspect_ratio;
   if (cmd == RETRO_ENVIRONMENT_SET_PIXEL_FORMAT && reject_format)
      return false;
   if (cmd == RETRO_ENVIRONMENT_SET_MESSAGE)
      messages++;
   (void)data;
   return true;
}
static void video(const void *pixels, unsigned width, unsigned height,
                  size_t pitch)
{
   last_pitch = pitch;
   if (!pixels)
      return;
   last_picture = pixels;
   CHECK(width == 720 && height == 576 && pitch == width * 4);
   pictures++;
}
static size_t audio(const int16_t *pcm, size_t frames)
{
   CHECK(pcm != NULL && frames <= 1600);
   if (refuse_audio)
      return 0;
   if (frames > 73)
      frames = 73;
   samples += frames;
   return frames;
}
static void poll(void)
{
}
static int16_t input(unsigned port, unsigned device, unsigned index,
                     unsigned id)
{
   (void)port;
   (void)device;
   (void)index;
   return id == RETRO_DEVICE_ID_JOYPAD_START && start_button;
}
static void run(void)
{
   dvd_media_run(environment, video, audio, poll, input);
}
static void unload(void)
{
   unsigned i;
   tracked = dvd_current;
   retro_atomic_store_relaxed_int(&retired, 0);
   dvd_media_unload();
   CHECK(!dvd_media_active());
   for (i = 0; i < 5000 && !retro_atomic_load_acquire_int(&retired); i++)
      pause_test_thread();
   CHECK(retro_atomic_load_acquire_int(&retired));
   tracked = NULL;
}
static dvd_media_t *test_player_new(void)
{
   dvd_media_t *p = (dvd_media_t *)calloc(1, sizeof(*p));
   if (p && !dvd_video_allocate(p))
   {
      free(p);
      return NULL;
   }
   return p;
}

static void presentation(void)
{
   dvd_media_t *p = test_player_new();
   unsigned i;
   bool rate_boundary = false;
   CHECK(p != NULL);
   if (!p)
      return;
   CHECK(retro_eventcount_init_lock_free(&p->wake));
   retro_atomic_store_relaxed_int(&p->refs, 1);
   p->width = 720;
   p->height = 576;
   p->sample_rate = 48000;
   for (i = 0; i < 4; i++)
   {
      p->video[i].width = 720;
      p->video[i].height = 576;
      p->video[i].pts = (i % 2) * 3600;
      p->video[i].epoch = i / 2;
   }
   for (i = 0; i < 3; i++)
   {
      p->audio[i].epoch = i ? 1 : 0;
      p->audio[i].rate = i == 1 ? 96000 : 48000;
      p->audio[i].frames = 480;
   }
   retro_atomic_store_release_size(&p->vw, 4);
   retro_atomic_store_release_size(&p->aw, 3);
   dvd_current = p;
   p->clock_valid = true;
   refuse_audio = true;
   run();
   CHECK(p->clock == 0 && !samples && !p->audio_offset);
   CHECK(p->video[0].pixels != last_picture);
   {
      const uint32_t *borrowed = (const uint32_t *)last_picture;
      uint32_t held = borrowed[0];
      p->video[0].pixels[0] = held ^ 0x00ffffff;
      CHECK(borrowed[0] == held);
   }
   refuse_audio = false;
   for (i = 0; i < 32 && retro_atomic_load_relaxed_size(&p->vr) < 4; i++)
   {
      run();
      if (p->sample_rate == 96000)
      {
         CHECK(retro_atomic_load_relaxed_size(&p->ar) == 2 &&
               published_rate == 96000);
         rate_boundary = true;
      }
   }
   CHECK(pictures == 4 && samples == 1440 && p->epoch == 1 && rate_boundary &&
         published_rate == 48000);
   unload();
   p = test_player_new();
   CHECK(p != NULL);
   if (!p)
      return;
   CHECK(retro_eventcount_init_lock_free(&p->wake));
   retro_atomic_store_relaxed_int(&p->refs, 1);
   p->width = 720;
   p->height = 576;
   p->aspect = 2;
   p->sample_rate = 48000;
   dvd_current = p;
   published_rate = 96000;
   published_aspect = 16.0f / 9.0f;
   run();
   CHECK(published_rate == 48000 && published_aspect == 4.0f / 3.0f);
   CHECK(last_pitch == 720 * sizeof(uint32_t));
   unload();
   pictures = messages = 0;
   samples = 0;
}

static void navigation_publication(void)
{
   dvd_media_t *p = test_player_new();
   dvd_command_t command;
   unsigned i;
   CHECK(p != NULL);
   if (!p)
      return;
   CHECK(retro_eventcount_init_lock_free(&p->wake));
   retro_atomic_store_relaxed_int(&p->refs, 1);
   retro_atomic_store_relaxed_int(&p->navigation, 1);
   retro_atomic_store_relaxed_int(&p->generation, 2);
   p->width = 720;
   p->height = 576;
   p->sample_rate = 48000;
   p->video[0].epoch = p->audio[0].epoch = 1;
   p->video[1].epoch = p->audio[1].epoch = 2;
   p->video[1].width = 720;
   p->video[1].height = 576;
   p->video[1].domain = RDVD_NAV_VMGM;
   p->video[1].route = 7;
   p->video[1].prohibited = 1u << 19;
   p->audio[1].rate = 48000;
   p->audio[1].frames = 480;
   retro_atomic_store_release_size(&p->vw, 2);
   retro_atomic_store_release_size(&p->aw, 2);
   dvd_current = p;
   run();
   CHECK(pictures == 1 && samples == 480);
   CHECK(retro_atomic_load_acquire_size(&p->vr) == 2 &&
         retro_atomic_load_acquire_size(&p->ar) == 2);
   CHECK(p->presented_epoch == 2 && p->presented_route == 7 &&
         p->presented_domain == RDVD_NAV_VMGM);
   CHECK(p->epoch == 2 && p->clock_valid &&
         retro_atomic_load_acquire_int(&p->media_epoch) == 2);
   CHECK(!(retro_atomic_load_acquire_int(&p->media_sequence) & 1));
   start_button = true;
   run();
   CHECK(!p->paused);
   start_button = false;
   memset(&command, 0, sizeof(command));
   command.epoch = 2;
   command.route = 7;
   for (i = 0; i < DVD_COMMAND_SLOTS; i++)
      CHECK(dvd_command_push(p, &command));
   CHECK(!dvd_command_push(p, &command));
   unload();
   pictures = messages = 0;
   samples = 0;
}

static void angle_cell_support(void)
{
   uint8_t bytes[266];
   rdvd_nav_view_t view;
   memset(bytes, 0, sizeof(bytes));
   memset(&view, 0, sizeof(view));
   bytes[2] = bytes[3] = 1;
   bytes[231] = 236;
   bytes[233] = 238;
   bytes[234] = 1;
   bytes[235] = 6;
   bytes[236] = bytes[263] = bytes[265] = 1;
   CHECK(rdvd_pgc_read(bytes, sizeof(bytes), &view.pgc));
   view.location.cell = 1;
   CHECK(dvd_navigation_cell_supported(&view));
   /* Same valid cell bounds, but an ILVU payload cannot be read as one
    * continuous movie range without mixing angle pictures. */
   bytes[238] = 4;
   CHECK(!dvd_navigation_cell_supported(&view));
   bytes[238] = 0;
   view.location.cell = 2;
   CHECK(!dvd_navigation_cell_supported(&view));
}
static void audio_capacity(void)
{
   dvd_media_t *p = (dvd_media_t*)calloc(1, sizeof(*p));
   rdvd_decoded_t out;
   static float pcm[DVD_AUDIO_FRAMES * 6];
   size_t i, write = 0;
   CHECK(p != NULL);
   if (!p) return;
   memset(&out, 0, sizeof(out));
   out.pcm = pcm;
   out.frames = DVD_AUDIO_FRAMES;
   out.channels = 6;
   out.layout = 0x60f; /* FL FR FC LFE SL SR. */
   out.sample_rate = 48000;
   out.pts = 90000;
   for (i = 0; i < DVD_AUDIO_FRAMES; i++)
   {
      pcm[i * 6] = 0.125f;
      pcm[i * 6 + 1] = -0.25f;
      pcm[i * 6 + 2] = 0.0625f;
      pcm[i * 6 + 3] = 0.5f;
      pcm[i * 6 + 4] = -0.0625f;
      pcm[i * 6 + 5] = 0.125f;
   }
   CHECK(dvd_audio(p, &out, &write, 2, 3));
   CHECK(write == 1 && p->audio[0].frames == DVD_AUDIO_FRAMES);
   CHECK(p->audio[0].pts == 90000 && p->audio[0].epoch == 2);
   for (i = 0; i < DVD_AUDIO_FRAMES; i++)
   {
      CHECK(p->audio[0].pcm[i * 2] == dvd_sample(0.125f));
      CHECK(p->audio[0].pcm[i * 2 + 1] ==
            dvd_sample(-0.25f + 0.0625f * 0.70710678f + 0.125f * 0.70710678f));
   }
   out.frames++;
   CHECK(!dvd_audio(p, &out, &write, 2, 3));
   free(p);
}
int main(int argc, char **argv)
{
   unsigned i;
   uint64_t clock;
   bool silent = argc > 2 && !strcmp(argv[2], "--video-only");
   bool probe = argc > 2 && !strcmp(argv[2], "--probe");
   unsigned expected = argc > 3 ? (unsigned)atoi(argv[3]) : 8;
   CHECK(argc >= 2);
   if (argc < 2)
      return 1;
   presentation();
   audio_capacity();
   angle_cell_support();
   CHECK(dvd_software_region(0xfd) == 2 && dvd_software_region(0xfe) == 1);
   CHECK(dvd_software_region(0) == 1 && dvd_software_region(255) == 0);
   navigation_publication();
   CHECK(dvd_media_load(argv[1], environment));
   if (!dvd_current)
      return 1;
   for (i = 0; i < 10000; i++)
   {
      run();
      pause_test_thread();
      if (probe && pictures >= 25 && samples >= 32000)
         break;
      if (retro_atomic_load_acquire_int(&dvd_current->result) &&
          retro_atomic_load_acquire_size(&dvd_current->ar) ==
              retro_atomic_load_acquire_size(&dvd_current->aw) &&
          retro_atomic_load_acquire_size(&dvd_current->vr) ==
              retro_atomic_load_acquire_size(&dvd_current->vw))
         break;
   }
   CHECK(i < 10000 && !messages && pictures >= expected);
   CHECK(silent ? samples == 0 : samples >= 1000);
   if (argc > 2 && !strcmp(argv[2], "--96k"))
      CHECK(dvd_current->sample_rate == 96000);
   start_button = true;
   run();
   clock = dvd_current->clock;
   start_button = false;
   run();
   run();
   CHECK(dvd_current->paused && dvd_current->clock == clock);
   reject_format = true;
   {
      dvd_media_t *old = dvd_current;
      dvd_media_reset();
      CHECK(dvd_current == old && dvd_current->paused);
   }
   reject_format = false;
   unload();
   /* Cancellation while a producer is parked on its full video queue. */
   CHECK(dvd_media_load(argv[1], environment));
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_size(&dvd_current->vw) == DVD_VIDEO_SLOTS ||
          retro_atomic_load_acquire_int(&dvd_current->result))
         break;
      pause_test_thread();
   }
   CHECK(i < 5000);
   unload();
   CHECK(dvd_media_load("missing-dvd-test-file.ifo", environment));
   for (i = 0; i < 5000 && !retro_atomic_load_acquire_int(&dvd_current->result);
        i++)
      pause_test_thread();
   run();
   run();
   CHECK(messages == 1);
   unload();
   printf("DVD media worker: %u failures; %u pictures, %lu audio frames\n",
          failures, pictures, (unsigned long)samples);
   return failures ? 1 : 0;
}
