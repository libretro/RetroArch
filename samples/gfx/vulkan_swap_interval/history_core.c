/* A core whose every frame is the opposite of the last: white, black,
 * white. A shader that takes one frame from the one before it draws
 * white all the time, for as long as the frame before is the core's. */
#include <stdint.h>
#include <string.h>

#include <libretro.h>

#define SIZE 64

static retro_environment_t        environ_cb;
static retro_video_refresh_t      video_cb;
static retro_audio_sample_batch_t audio_cb;
static retro_input_poll_t         poll_cb;
static uint32_t frame[SIZE * SIZE];
static int16_t  silence[800 * 2];

void retro_set_environment(retro_environment_t cb)
{
   bool no_content = true;
   environ_cb      = cb;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_content);
}

void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }

void retro_init(void) { }
void retro_deinit(void) { }
unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "History";
   info->library_version  = "1";
   info->valid_extensions = "";
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->geometry.base_width   = info->geometry.max_width  = SIZE;
   info->geometry.base_height  = info->geometry.max_height = SIZE;
   info->geometry.aspect_ratio = 1.0f;
   info->timing.fps            = 60.0;
   info->timing.sample_rate    = 48000.0;
}

void retro_run(void)
{
   poll_cb();
   memset(frame, frame[0] ? 0x00 : 0xff, sizeof(frame));
   video_cb(frame, SIZE, SIZE, SIZE * sizeof(uint32_t));
   audio_cb(silence, 800);
}

bool retro_load_game(const struct retro_game_info *info)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   (void)info;
   return environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
}

bool retro_load_game_special(unsigned type,
      const struct retro_game_info *info, size_t num)
{
   (void)type; (void)info; (void)num;
   return false;
}

void retro_unload_game(void) { }
void retro_reset(void) { }
void retro_set_controller_port_device(unsigned port, unsigned device) { (void)port; (void)device; }
size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t len) { (void)data; (void)len; return false; }
bool retro_unserialize(const void *data, size_t len) { (void)data; (void)len; return false; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned i, bool on, const char *code) { (void)i; (void)on; (void)code; }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
