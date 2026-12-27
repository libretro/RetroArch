/* A core for run.sh: a steady picture, 60 frames a second, and a line
 * on stdout as each frame begins. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libretro.h>

#define W 64
#define H 48

static retro_video_refresh_t video_cb;
static retro_environment_t   environ_cb;
static uint32_t frame[W * H];
static unsigned count;

void retro_set_environment(retro_environment_t cb)
{
   bool no_game = true;
   environ_cb   = cb;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
}
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { (void)cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }

void retro_init(void)
{
   unsigned i;
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
   for (i = 0; i < W * H; i++)
      frame[i] = ((i % W) * 4) << 16 | ((i / W) * 5) << 8 | 0x40;
}
void retro_deinit(void) { }
unsigned retro_api_version(void) { return RETRO_API_VERSION; }
void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "shader_start";
   info->library_version  = "1";
   info->valid_extensions = "";
}
void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->geometry.base_width  = info->geometry.max_width  = W;
   info->geometry.base_height = info->geometry.max_height = H;
   info->timing.fps           = 60.0;
   info->timing.sample_rate   = 48000.0;
}
void retro_set_controller_port_device(unsigned port, unsigned device)
{ (void)port; (void)device; }
void retro_reset(void) { }
void retro_run(void)
{
   printf("shader_start frame %u\n", count++);
   fflush(stdout);
   video_cb(frame, W, H, W * sizeof(*frame));
   usleep(1000000 / 60);
}
size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t len) { (void)data; (void)len; return false; }
bool retro_unserialize(const void *data, size_t len) { (void)data; (void)len; return false; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned i, bool on, const char *code)
{ (void)i; (void)on; (void)code; }
bool retro_load_game(const struct retro_game_info *game) { (void)game; return true; }
bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t num)
{ (void)type; (void)info; (void)num; return false; }
void retro_unload_game(void) { }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
