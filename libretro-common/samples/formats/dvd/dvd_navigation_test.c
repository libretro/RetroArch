/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Authored, original DVD fixture through the real asynchronous worker and
 * libretro frontend callbacks. Generate with dvd_menu_fixture.py first. */
#include <retro_posix_source.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <retro_atomic.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

static void *tracked_context;
static retro_atomic_int_t context_retired;
static void navigation_free(void *pointer)
{
   if (pointer == tracked_context)
      retro_atomic_store_release_int(&context_retired, 1);
   free(pointer);
}
#define free navigation_free
#include "../../../media/dvd_media.c"
#undef free

static unsigned failures, pictures, messages;
static unsigned observed_domain, observed_title, observed_chapter;
static unsigned observed_epoch, observed_route;
static unsigned measure_chapter, tone_frames, tone_crossings;
static int previous_sample;
static uint32_t buttons, corner, vmgm_border[2], vtsm_border[3];
static unsigned output_rate = 48000;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "line %u: %s\n", \
      (unsigned)__LINE__, #c); failures++; } } while (0)
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "line %u: %s\n", \
      (unsigned)__LINE__, #c); failures++; goto stop; } } while (0)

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

static bool environment(unsigned command, void *data)
{
   if (command == RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO)
      output_rate = (unsigned)((struct retro_system_av_info*)data)->timing.sample_rate;
   if (command == RETRO_ENVIRONMENT_SET_MESSAGE)
   {
      const struct retro_message *message = (const struct retro_message*)data;
      fprintf(stderr, "DVD message: %s\n", message->msg);
      messages++;
   }
   return true;
}

static void video(const void *pixels, unsigned width, unsigned height, size_t pitch)
{
   const uint32_t *p = (const uint32_t*)pixels;
   size_t stride = pitch / sizeof(uint32_t);
   if (!pixels)
      return;
   CHECK(width == 720 && height == 576 && pitch == width * sizeof(uint32_t));
   if (width != 720 || height != 576 || stride < width)
      return;
   pictures++;
   observed_domain = dvd_current->presented_domain;
   observed_title = dvd_current->presented_title;
   observed_chapter = dvd_current->presented_chapter;
   observed_epoch = dvd_current->presented_epoch;
   observed_route = dvd_current->presented_route;
   corner = p[20 * stride + 20] & 0xffffffu;
   vmgm_border[0] = p[160 * stride + 120] & 0xffffffu;
   vmgm_border[1] = p[280 * stride + 120] & 0xffffffu;
   vtsm_border[0] = p[130 * stride + 120] & 0xffffffu;
   vtsm_border[1] = p[250 * stride + 120] & 0xffffffu;
   vtsm_border[2] = p[370 * stride + 120] & 0xffffffu;
}

static size_t audio(const int16_t *pcm, size_t frames)
{
   size_t i;
   CHECK(pcm != NULL);
   /* Repeated partial accepts exercise the frontend's retained audio span. */
   if (frames > 97)
      frames = 97;
   if (observed_domain == RDVD_NAV_TITLE && observed_chapter == measure_chapter)
   {
      for (i = 0; i < frames; i++)
      {
         int sample = pcm[2 * i];
         if (tone_frames > 2048 && previous_sample <= 0 && sample > 0)
            tone_crossings++;
         previous_sample = sample;
         tone_frames++;
      }
   }
   return frames;
}

static void poll(void)
{
}

static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
   (void)port;
   (void)index;
   return device == RETRO_DEVICE_JOYPAD && id < 32 && (buttons & (1u << id)) ? 1 : 0;
}

static void run(void)
{
   dvd_media_run(environment, video, audio, poll, input);
}

static void press(unsigned id)
{
   buttons = 1u << id;
   run();
   buttons = 0;
   run();
}

static bool wait_domain(unsigned domain, unsigned chapter, bool still)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      run();
      if (pictures && observed_domain == domain
            && (!chapter || observed_chapter == chapter)
            && (!still || retro_atomic_load_acquire_int(&dvd_current->still)))
         return true;
      if (messages)
         break;
      pause_test_thread();
   }
   fprintf(stderr, "Timed out domain%u chapter%u still%d: observed%u/%u/%u epoch%u route%u pictures%u\n",
         domain, chapter, (int)still, observed_domain, observed_title, observed_chapter,
         observed_epoch, observed_route, pictures);
   fprintf(stderr, "Frontend clock%lu queuesvideo%lu/%lu audio%lu/%lu still%d result%d\n",
         (unsigned long)dvd_current->clock,
         (unsigned long)retro_atomic_load_acquire_size(&dvd_current->vr),
         (unsigned long)retro_atomic_load_acquire_size(&dvd_current->vw),
         (unsigned long)retro_atomic_load_acquire_size(&dvd_current->ar),
         (unsigned long)retro_atomic_load_acquire_size(&dvd_current->aw),
         retro_atomic_load_acquire_int(&dvd_current->still),
         retro_atomic_load_acquire_int(&dvd_current->result));
   return false;
}

static bool wait_border(unsigned menu, unsigned selected)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      uint32_t color;
      run();
      color = menu == RDVD_NAV_VMGM ? vmgm_border[selected - 1] : vtsm_border[selected - 1];
      if (observed_domain == menu && color == 0xffff00u)
         return true;
      if (messages)
         break;
      pause_test_thread();
   }
   fprintf(stderr, "Missing yellow selection%u in menu%u: VMGM%06lx/%06lx VTS%06lx/%06lx/%06lx\n",
         selected, menu, (unsigned long)vmgm_border[0], (unsigned long)vmgm_border[1],
         (unsigned long)vtsm_border[0], (unsigned long)vtsm_border[1], (unsigned long)vtsm_border[2]);
   return false;
}

static void measure(unsigned chapter)
{
   measure_chapter = chapter;
   tone_frames = tone_crossings = 0;
   previous_sample = 0;
}

static void check_tone(unsigned expected)
{
   unsigned i;
   double frequency;
   for (i = 0; i < 5000 && tone_frames < 10000; i++)
   {
      run();
      pause_test_thread();
   }
   CHECK(tone_frames >= 10000 && output_rate == 48000);
   frequency = tone_frames > 2049
      ? (double)tone_crossings * output_rate / (tone_frames - 2049) : 0;
   printf("Chapter%u: %.1f Hz from %u PCM frames\n", measure_chapter, frequency, tone_frames);
   CHECK(frequency > expected - 12 && frequency < expected + 12);
}

static void retire(void)
{
   unsigned i;
   tracked_context = dvd_current;
   retro_atomic_store_relaxed_int(&context_retired, 0);
   dvd_media_unload();
   CHECK(!dvd_media_active());
   for (i = 0; i < 10000 && !retro_atomic_load_acquire_int(&context_retired); i++)
      pause_test_thread();
   CHECK(retro_atomic_load_acquire_int(&context_retired));
   tracked_context = NULL;
}

static void stale_commands(void)
{
   dvd_command_t command;
   unsigned i, epoch = observed_epoch, route = observed_route;
   size_t target;
   memset(&command, 0, sizeof(command));
   command.epoch = epoch + 1;
   command.route = route;
   command.buttons = 1u << RETRO_DEVICE_ID_JOYPAD_B;
   CHECK(dvd_command_push(dvd_current, &command));
   command.epoch = epoch;
   command.route = route + 1;
   CHECK(dvd_command_push(dvd_current, &command));
   target = retro_atomic_load_acquire_size(&dvd_current->cw);
   for (i = 0; i < 5000 && retro_atomic_load_acquire_size(&dvd_current->cr) != target; i++)
   {
      run();
      pause_test_thread();
   }
   CHECK(retro_atomic_load_acquire_size(&dvd_current->cr) == target);
   CHECK(observed_domain == RDVD_NAV_VMGM && observed_epoch == epoch
         && observed_route == route && vmgm_border[0] == 0xffff00u);
}

static bool journey(const char *path)
{
   dvd_media_state_t state;
   unsigned epoch, route, before, i, selected;
   char label[32];
   unsigned initial_failures = failures;
   uint64_t clock;
   pictures = messages = 0;
   buttons = 0;
   measure(0);
   observed_domain = (unsigned)-1;
   printf("Navigation fixture: %s\n", path);
   CHECK(dvd_media_load(path, environment));
   if (!dvd_media_active())
      return false;
   REQUIRE(wait_domain(RDVD_NAV_VMGM, 0, true));
   REQUIRE(wait_border(RDVD_NAV_VMGM, 1));
   CHECK(!dvd_media_seek(0));
   CHECK(!dvd_media_choices(DVD_MEDIA_CHAPTER, NULL));
   CHECK(!dvd_media_select(DVD_MEDIA_CHAPTER, 0));
   CHECK(vmgm_border[1] == 0x808080u);
   stale_commands();
   epoch = observed_epoch; route = observed_route; before = pictures;
   press(RETRO_DEVICE_ID_JOYPAD_DOWN);
   REQUIRE(wait_border(RDVD_NAV_VMGM, 2));
   CHECK(vmgm_border[0] == 0x808080u && pictures > before);
   CHECK(observed_epoch == epoch && observed_route == route);
   press(RETRO_DEVICE_ID_JOYPAD_B);
   REQUIRE(wait_domain(RDVD_NAV_VTS_MENU, 0, true));
   REQUIRE(wait_border(RDVD_NAV_VTS_MENU, 1));
   press(RETRO_DEVICE_ID_JOYPAD_DOWN);
   REQUIRE(wait_border(RDVD_NAV_VTS_MENU, 2));
   measure(2);
   press(RETRO_DEVICE_ID_JOYPAD_B);
   REQUIRE(wait_domain(RDVD_NAV_TITLE, 2, false));
   CHECK(dvd_media_state(&state));
   CHECK(dvd_media_choices(DVD_MEDIA_CHAPTER, &selected) == 2 && selected == 1);
   CHECK(dvd_media_choice_label(DVD_MEDIA_CHAPTER, 1, label, sizeof(label))
         && !strcmp(label, "2"));
   CHECK(!dvd_media_select(DVD_MEDIA_CHAPTER, 2));
   CHECK(state.duration_ticks == 4 * 90000 + 3600); /* Authored PAL tail frame. */
   CHECK(state.position_ticks >= 2 * 90000 && state.position_ticks <= state.duration_ticks);
   CHECK(((corner >> 0) & 255) > ((corner >> 16) & 255) + 60);
   CHECK(observed_epoch != epoch);
   check_tone(880);
   CHECK(state.seekable);
   CHECK(dvd_media_seek(45000));
   CHECK(!dvd_media_seek(90000));
   for (i = 0; i < 5000; i++)
   {
      run();
      CHECK(dvd_media_state(&state));
      if (!state.seeking) break;
      pause_test_thread();
   }
   CHECK(i < 5000 && !state.seek_failed && state.chapter == 1);
   CHECK(state.position_ticks < 90000);
   CHECK(dvd_media_pause(true));
   CHECK(dvd_media_seek(270000));
   for (i = 0; i < 5000; i++)
   {
      run();
      CHECK(dvd_media_state(&state));
      if (!state.seeking) break;
      pause_test_thread();
   }
   CHECK(i < 5000 && !state.seek_failed && state.paused && state.chapter == 2);
   CHECK(state.position_ticks >= 2 * 90000 && state.position_ticks <= 270000);
   clock = dvd_current->clock;
   before = pictures;
   for (i = 0; i < 64; i++) run();
   CHECK(dvd_current->clock == clock && pictures == before);
   CHECK(dvd_media_pause(false));
   press(RETRO_DEVICE_ID_JOYPAD_Y);
   REQUIRE(wait_domain(RDVD_NAV_VTS_MENU, 0, true));
   REQUIRE(wait_border(RDVD_NAV_VTS_MENU, 1));
   press(RETRO_DEVICE_ID_JOYPAD_DOWN);
   REQUIRE(wait_border(RDVD_NAV_VTS_MENU, 2));
   press(RETRO_DEVICE_ID_JOYPAD_DOWN);
   REQUIRE(wait_border(RDVD_NAV_VTS_MENU, 3));
   epoch = observed_epoch;
   CHECK(dvd_media_command(1u << RETRO_DEVICE_ID_JOYPAD_B));
   REQUIRE(wait_domain(RDVD_NAV_TITLE, 2, false));
   CHECK(((corner >> 0) & 255) > ((corner >> 16) & 255) + 60);
   CHECK(observed_epoch != epoch);
   press(RETRO_DEVICE_ID_JOYPAD_START);
   clock = dvd_current->clock;
   before = pictures;
   for (i = 0; i < 64; i++)
      run();
   CHECK(dvd_current->clock == clock && pictures == before);
   press(RETRO_DEVICE_ID_JOYPAD_START);
   measure(1);
   press(RETRO_DEVICE_ID_JOYPAD_L);
   REQUIRE(wait_domain(RDVD_NAV_TITLE, 1, false));
   CHECK(((corner >> 16) & 255) > (corner & 255) + 60);
   check_tone(440);
   measure(2);
   press(RETRO_DEVICE_ID_JOYPAD_R);
   REQUIRE(wait_domain(RDVD_NAV_TITLE, 2, false));
   CHECK((corner & 255) > ((corner >> 16) & 255) + 60);
   CHECK(!messages);
   CHECK(dvd_media_select(DVD_MEDIA_CHAPTER, 0));
   REQUIRE(wait_domain(RDVD_NAV_TITLE, 1, false));
   CHECK(dvd_media_choices(DVD_MEDIA_CHAPTER, &selected) == 2 && !selected);
stop:
   retire();
   if (failures != initial_failures)
      return false;
   /* Immediate retirement while metadata/decoder initialization may still
    * be running exercises worker cancellation and detached ownership. */
   CHECK(dvd_media_load(path, environment));
   if (dvd_media_active())
      retire();
   return true;
}

/* Exercise sparse logical stream IDs without requiring an authored disc. */
static void track_choices(void)
{
   static dvd_media_t player;
   rdvd_nav_view_t view;
   rdvd_vm_t vm;
   unsigned selected;
   char label[32];
   uint8_t ifo[1024] = {0}, pgc[236] = {0};
   memset(&view, 0, sizeof(view));
   memset(&vm, 0, sizeof(vm));
   view.ifo.data = ifo;
   view.ifo.size = sizeof(ifo);
   view.pgc.data = pgc;
   view.pgc.size = sizeof(pgc);
   view.location.domain = player.presented_domain = RDVD_NAV_TITLE;
   view.chapter_count = 2;
   ifo[0x203] = 3;
   ifo[0x214] = 4 << 5;
   memcpy(ifo + 0x216, "en", 2);
   pgc[12] = pgc[16] = 128;
   ifo[0x255] = 2;
   memcpy(ifo + 0x25e, "fr", 2);
   pgc[32] = 128;
   vm.sprm[1] = 2;
   vm.sprm[2] = 65;
   view.subpicture_enabled = true;
   dvd_navigation_choices(&view, &vm, &player.choices);
   if (!retro_eventcount_init_lock_free(&player.wake))
   {
      CHECK(false);
      return;
   }
   dvd_current = &player;
   retro_atomic_store_release_int(&player.navigation, 1);
   CHECK(dvd_media_choices(DVD_MEDIA_AUDIO, &selected) == 2 && selected == 1);
   CHECK(dvd_media_choice_label(DVD_MEDIA_AUDIO, 1, label, sizeof(label))
         && !strcmp(label, "3 en LPCM"));
   CHECK(dvd_media_choices(DVD_MEDIA_SUBTITLE, &selected) == 2 && selected == 1);
   CHECK(dvd_media_choice_label(DVD_MEDIA_SUBTITLE, 1, label, sizeof(label))
         && !strcmp(label, "2 fr"));
   CHECK(dvd_media_select(DVD_MEDIA_AUDIO, 1) && player.commands[0].target == 2);
   CHECK(dvd_media_select(DVD_MEDIA_SUBTITLE, 1) && player.commands[1].target == 65);
   CHECK(dvd_media_select(DVD_MEDIA_SUBTITLE, 0) && !player.commands[2].target);
   CHECK(!dvd_media_select(DVD_MEDIA_SUBTITLE, 2));
   view.prohibited = (1u << 20) | (1u << 21) | (1u << 5);
   dvd_navigation_choices(&view, &vm, &player.choices);
   CHECK(!dvd_media_choices(DVD_MEDIA_AUDIO, NULL));
   CHECK(!dvd_media_choices(DVD_MEDIA_SUBTITLE, NULL));
   CHECK(!dvd_media_choices(DVD_MEDIA_CHAPTER, NULL));
   dvd_current = NULL;
   retro_eventcount_free(&player.wake);
}

int main(int argc, char **argv)
{
   int i;
   track_choices();
   if (argc == 2 && !strcmp(argv[1], "--choices-only"))
      return failures ? 1 : 0;
   if (argc < 2)
   {
      fprintf(stderr, "Usage: dvdnavigation_test authored.iso [VIDEO_TS ...]\n");
      return 1;
   }
   CHECK(!dvd_media_probe(NULL));
   CHECK(!dvd_media_probe("missing-dvd-probe.iso"));
   CHECK(!dvd_media_active());
   for (i = 1; i < argc; i++)
   {
      if (!strcmp(argv[i], "--reject") && i + 1 < argc)
      {
         CHECK(!dvd_media_probe(argv[++i]));
         continue;
      }
      CHECK(dvd_media_probe(argv[i]));
      CHECK(!dvd_media_active());
      journey(argv[i]);
   }
   CHECK(dvd_media_load_joinable(argv[1], environment));
   dvd_media_shutdown();
   CHECK(!dvd_media_active());
   printf("DVD navigation integration: %u failures\n", failures);
   return failures ? 1 : 0;
}
