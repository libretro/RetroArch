/* A core for run.sh: a steady picture, 60 frames a second, and a line
 * on stdout as each frame begins. With SHADER_START_HW set ("gl" for the
 * gl driver's kind of context, else glcore's) the picture is drawn by
 * OpenGL, in a context of the core's own: a colour, and another in one
 * corner. */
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

#define GL_FRAMEBUFFER      0x8D40
#define GL_SCISSOR_TEST     0x0C11
#define GL_COLOR_BUFFER_BIT 0x4000
static struct retro_hw_render_callback hw;
static void (*gl_bind_framebuffer)(unsigned target, unsigned name);
static void (*gl_clear_color)(float r, float g, float b, float a);
static void (*gl_clear)(unsigned mask);
static void (*gl_scissor)(int x, int y, int w, int h);
static void (*gl_enable)(unsigned cap);
static void (*gl_disable)(unsigned cap);

static void hw_reset(void)
{
   *(retro_proc_address_t*)&gl_bind_framebuffer = hw.get_proc_address("glBindFramebuffer");
   *(retro_proc_address_t*)&gl_clear_color      = hw.get_proc_address("glClearColor");
   *(retro_proc_address_t*)&gl_clear            = hw.get_proc_address("glClear");
   *(retro_proc_address_t*)&gl_scissor          = hw.get_proc_address("glScissor");
   *(retro_proc_address_t*)&gl_enable           = hw.get_proc_address("glEnable");
   *(retro_proc_address_t*)&gl_disable          = hw.get_proc_address("glDisable");
}

static void hw_destroy(void) { gl_clear = NULL; }

static void hw_draw(void)
{
   if (!gl_clear)
      return;
   gl_bind_framebuffer(GL_FRAMEBUFFER, (unsigned)hw.get_current_framebuffer());
   gl_disable(GL_SCISSOR_TEST);
   gl_clear_color(0.25f, 0.5f, 0.75f, 1.0f);
   gl_clear(GL_COLOR_BUFFER_BIT);
   gl_enable(GL_SCISSOR_TEST);
   gl_scissor(0, 0, W / 4, H / 4);
   gl_clear_color(0.75f, 0.25f, 0.5f, 1.0f);
   gl_clear(GL_COLOR_BUFFER_BIT);
   gl_disable(GL_SCISSOR_TEST);
}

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
   if (hw.context_type)
   {
      hw_draw();
      video_cb(RETRO_HW_FRAME_BUFFER_VALID, W, H, 0);
   }
   else
      video_cb(frame, W, H, W * sizeof(*frame));
   usleep(1000000 / 60);
}
size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t len) { (void)data; (void)len; return false; }
bool retro_unserialize(const void *data, size_t len) { (void)data; (void)len; return false; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned i, bool on, const char *code)
{ (void)i; (void)on; (void)code; }
bool retro_load_game(const struct retro_game_info *game)
{
   (void)game;
   if (!getenv("SHADER_START_HW"))
      return true;
   hw.context_type       = strcmp(getenv("SHADER_START_HW"), "gl")
         ? RETRO_HW_CONTEXT_OPENGL_CORE : RETRO_HW_CONTEXT_OPENGL;
   if (hw.context_type == RETRO_HW_CONTEXT_OPENGL_CORE)
   {
      hw.version_major   = 3;
      hw.version_minor   = 2;
   }
   hw.bottom_left_origin = true;
   hw.context_reset      = hw_reset;
   hw.context_destroy    = hw_destroy;
   return environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw);
}
bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t num)
{ (void)type; (void)info; (void)num; return false; }
void retro_unload_game(void) { }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
