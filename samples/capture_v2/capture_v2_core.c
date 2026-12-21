/* A libretro core that asks for version 2 of the camera and microphone
 * interfaces and writes down what it was given, for run.sh to compare
 * with what the frontend's settings say it should be.
 *
 * It runs without content. At load it asks for the camera
 * (RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE_V2) and for the microphone
 * twice, as version 1 and as version 2, each time into a struct filled
 * with a guard byte, to see that a version 1 answer writes nothing past
 * the version 1 struct. A few frames in, once the drivers are up, it
 * starts the camera, reads both statuses again, stops the camera and
 * shuts the frontend down.
 *
 * The lines go to the file in CAPTURE_V2_OUT. */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>

#define GUARD 0xAB

static retro_environment_t s_env;
static retro_video_refresh_t s_video;
static FILE *s_out;
static unsigned s_frame;

static struct retro_camera_callback_v2 s_cam;
static bool s_cam_ok;
static struct retro_microphone_interface s_mic2;
static bool s_mic2_ok;

static void RETRO_CALLCONV on_frame(const uint32_t *buffer, unsigned width,
      unsigned height, size_t pitch)
{
   struct retro_camera_frame_info info;
   (void)buffer; (void)width; (void)height; (void)pitch;
   if (s_cam.get_frame_info && s_cam.get_frame_info(&info))
      fprintf(s_out, "camera frame %llu\n", (unsigned long long)info.sequence);
}

/* Whether every byte of [from, to) of the struct is still the guard */
static int untouched(const void *p, size_t from, size_t to)
{
   const unsigned char *b = (const unsigned char*)p;
   size_t i;
   for (i = from; i < to; i++)
      if (b[i] != GUARD)
         return 0;
   return 1;
}

static void probe_load(void)
{
   struct retro_microphone_interface mic;
   struct retro_camera_frame_info info;

   memset(&s_cam, 0, sizeof(s_cam));
   s_cam.interface_version     = RETRO_CAMERA_INTERFACE_VERSION;
   s_cam.caps                  = UINT64_C(1) << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER;
   s_cam.width                 = 640;
   s_cam.height                = 480;
   s_cam.frame_raw_framebuffer = on_frame;
   s_cam_ok = s_env(RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE_V2, &s_cam);
   fprintf(s_out, "camera_v2 ok=%d version=%u has_status=%d\n", s_cam_ok,
         s_cam.interface_version, s_cam.get_status != NULL);
   if (s_cam_ok && s_cam.get_frame_info)
      fprintf(s_out, "camera frame_info_outside_callback=%d\n",
            s_cam.get_frame_info(&info));

   /* A version 1 request: nothing past read_mic written */
   memset(&mic, GUARD, sizeof(mic));
   mic.interface_version = RETRO_MICROPHONE_INTERFACE_VERSION;
   fprintf(s_out, "mic_v1 ok=%d",
         s_env(RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE, &mic));
   fprintf(s_out, " beyond_v1_untouched=%d\n",
         untouched(&mic, offsetof(struct retro_microphone_interface, get_mic_status), sizeof(mic)));

   memset(&s_mic2, GUARD, sizeof(s_mic2));
   s_mic2.interface_version = RETRO_MICROPHONE_INTERFACE_VERSION_2;
   s_mic2_ok = s_env(RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE, &s_mic2);
   fprintf(s_out, "mic_v2 ok=%d version=%u has_open=%d status=%d\n", s_mic2_ok,
         s_mic2.interface_version, s_mic2_ok && s_mic2.open_mic != NULL,
         (s_mic2_ok && s_mic2.get_mic_status) ? (int)s_mic2.get_mic_status(NULL) : -1);
}

static void probe_running(void)
{
   if (s_cam_ok && s_cam.get_status)
   {
      fprintf(s_out, "camera status_before_start=%d\n", (int)s_cam.get_status());
      if (s_cam.start)
         s_cam.start();
      fprintf(s_out, "camera status_started=%d\n", (int)s_cam.get_status());
      if (s_cam.stop)
         s_cam.stop();
      fprintf(s_out, "camera status_stopped=%d\n", (int)s_cam.get_status());
   }
   if (s_mic2_ok && s_mic2.get_mic_status)
   {
      retro_microphone_t *m = NULL;
      if (s_mic2.open_mic)
      {
         retro_microphone_params_t params;
         params.rate = 16000;
         m = s_mic2.open_mic(&params);
      }
      fprintf(s_out, "mic opened=%d status=%d\n", m != NULL,
            (int)s_mic2.get_mic_status(m));
      if (m)
         s_mic2.close_mic(m);
   }
}

RETRO_API void retro_set_environment(retro_environment_t cb)
{
   bool no_game = true;
   s_env = cb;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
}
RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb) { s_video = cb; }
RETRO_API void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
RETRO_API void retro_set_input_poll(retro_input_poll_t cb) { (void)cb; }
RETRO_API void retro_set_input_state(retro_input_state_t cb) { (void)cb; }

RETRO_API void retro_init(void)
{
   const char *path = getenv("CAPTURE_V2_OUT");
   s_out = fopen(path ? path : "capture_v2.txt", "w");
   if (!s_out)
      s_out = stderr;
}
RETRO_API void retro_deinit(void)
{
   if (s_out && s_out != stderr)
      fclose(s_out);
   s_out = NULL;
}
RETRO_API unsigned retro_api_version(void) { return RETRO_API_VERSION; }

RETRO_API void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "capture_v2";
   info->library_version  = "1";
   info->valid_extensions = "";
}

RETRO_API void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->timing.fps            = 60.0;
   info->timing.sample_rate    = 48000.0;
   info->geometry.base_width   = 32;
   info->geometry.base_height  = 32;
   info->geometry.max_width    = 32;
   info->geometry.max_height   = 32;
   info->geometry.aspect_ratio = 1.0f;
}

RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device) { (void)port; (void)device; }
RETRO_API void retro_reset(void) { }

RETRO_API void retro_run(void)
{
   static uint32_t frame[32 * 32];
   if (++s_frame == 4)
   {
      probe_running();
      fflush(s_out);
      s_env(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
   }
   s_video(frame, 32, 32, 32 * sizeof(uint32_t));
}

RETRO_API size_t retro_serialize_size(void) { return 0; }
RETRO_API bool retro_serialize(void *data, size_t size) { (void)data; (void)size; return false; }
RETRO_API bool retro_unserialize(const void *data, size_t size) { (void)data; (void)size; return false; }
RETRO_API void retro_cheat_reset(void) { }
RETRO_API void retro_cheat_set(unsigned index, bool enabled, const char *code) { (void)index; (void)enabled; (void)code; }

RETRO_API bool retro_load_game(const struct retro_game_info *game)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   (void)game;
   s_env(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
   probe_load();
   fflush(s_out);
   return true;
}
RETRO_API bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t num)
{ (void)type; (void)info; (void)num; return false; }
RETRO_API void retro_unload_game(void) { }
RETRO_API unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
RETRO_API void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
RETRO_API size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
