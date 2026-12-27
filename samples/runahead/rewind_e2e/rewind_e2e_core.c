/* A core for rewind_e2e.py: its fast savestates have a layout of their own
 * at the size of its ordinary ones, as Beetle PSX's do, and it refuses a
 * state that is not of the kind it is told it gets. It counts what it is
 * asked for in the file REWIND_E2E_LOG names. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <libretro.h>

#define RAM_WORDS 65536

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_cb;
static retro_input_poll_t poll_cb;
static retro_input_state_t input_cb;

typedef struct
{
   uint32_t frame;
   uint32_t ram[RAM_WORDS];
} machine_t;

static machine_t m;
static uint16_t picture[64 * 64];
static FILE *out;
static unsigned runs, saves, loads, refused;

/* Each word follows from the frame alone, so a state tells if it is whole */
static uint32_t word(uint32_t frame, uint32_t i)
{
   return (i % 61) ? i * 2654435761u : (frame + i) * 2246822519u;
}

static void fill(machine_t *s, uint32_t frame)
{
   uint32_t i;
   s->frame = frame;
   for (i = 0; i < RAM_WORDS; i++)
      s->ram[i] = word(frame, i);
}

static int whole(const machine_t *s)
{
   uint32_t i;
   for (i = 0; i < RAM_WORDS; i++)
      if (s->ram[i] != word(s->frame, i))
         return 0;
   return 1;
}

static uint32_t kind(void)
{
   int context = 0;
   int av      = 0;
   environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context);
   environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av);
   /* the old question and the new one get the same answer */
   if (out && !(av & 4) != (context == RETRO_SAVESTATE_CONTEXT_NORMAL))
      fprintf(out, "disagree %d %d\n", av, context);
   return 0x4b494e44u + (uint32_t)context;
}

unsigned retro_api_version(void) { return RETRO_API_VERSION; }
void retro_set_environment(retro_environment_t cb)
{
   bool no_game = true;
   environ_cb   = cb;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
}
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_cb = cb; }
void retro_set_controller_port_device(unsigned port, unsigned device)
{ (void)port; (void)device; }

void retro_init(void)
{
   const char *path = getenv("REWIND_E2E_LOG");
   /* the second instance shares the file: append */
   if (path)
      out = fopen(path, "a");
   fill(&m, 0);
}

void retro_deinit(void)
{
   if (out)
      fclose(out);
   out = NULL;
}

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name    = "rewind_e2e";
   info->library_version = "1";
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->geometry.base_width  = info->geometry.max_width  = 64;
   info->geometry.base_height = info->geometry.max_height = 64;
   info->timing.fps           = 60.0;
   info->timing.sample_rate   = 48000.0;
}

void retro_reset(void) { fill(&m, 0); }

void retro_run(void)
{
   static const int16_t silence[1600];
   enum retro_execution_phase phase = RETRO_EXECUTION_PHASE_RETAINED;
   poll_cb();
   input_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A);
   fill(&m, m.frame + 1);
   runs++;
   environ_cb(RETRO_ENVIRONMENT_GET_EXECUTION_PHASE, &phase);
   if (out && phase == RETRO_EXECUTION_PHASE_RETAINED)
   {
      fprintf(out, "at %u runs %u saves %u loads %u refused %u\n",
            m.frame, runs, saves, loads, refused);
      fflush(out);
      /* No driver paces a frame here: give the presses time to arrive */
      usleep(8000);
   }
   video_cb(picture, 64, 64, 128);
   audio_cb(silence, 800);
}

size_t retro_serialize_size(void) { return sizeof(uint32_t) + sizeof(m); }

bool retro_serialize(void *data, size_t size)
{
   uint32_t k = kind();
   if (size < retro_serialize_size())
      return false;
   saves++;
   memcpy(data, &k, sizeof(k));
   memcpy((uint8_t*)data + sizeof(k), &m, sizeof(m));
   return true;
}

bool retro_unserialize(const void *data, size_t size)
{
   static machine_t in;
   uint32_t k;
   if (size < retro_serialize_size())
      return false;
   memcpy(&k, data, sizeof(k));
   memcpy(&in, (const uint8_t*)data + sizeof(k), sizeof(in));
   if (k != kind() || !whole(&in))
   {
      refused++;
      if (out)
         fprintf(out, "refused %x, told %x, whole %d\n", k, kind(), whole(&in));
      return false;
   }
   loads++;
   m = in;
   return true;
}

void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned index, bool enabled, const char *code)
{ (void)index; (void)enabled; (void)code; }

bool retro_load_game(const struct retro_game_info *game)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_RGB565;
   (void)game;
   return environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
}

bool retro_load_game_special(unsigned type, const struct retro_game_info *info,
      size_t num)
{ (void)type; (void)info; (void)num; return false; }
void retro_unload_game(void) { }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned id)
{ return id == RETRO_MEMORY_SYSTEM_RAM ? m.ram : NULL; }
size_t retro_get_memory_size(unsigned id)
{ return id == RETRO_MEMORY_SYSTEM_RAM ? sizeof(m.ram) : 0; }
