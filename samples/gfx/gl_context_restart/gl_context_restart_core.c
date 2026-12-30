/* An OpenGL hardware core for run.sh that asks for its context to be kept
 * (cache_context) and then has the frontend restart its video, four times
 * over, as a core does that changes the largest picture it can have.
 *
 * It fills one texture when it is given a context, and reads it back on
 * every frame. Kept, the contexts still hold it and context_reset was
 * called once; it says so on a line that starts with PASS or FAIL.
 *
 * Built with DROP_CONTEXT it does not ask, and each restart must bring a
 * working context of its own. */
#include <stdio.h>
#include <string.h>
#include <libretro.h>

#define W        64
#define H        48
#define RESTARTS 4
#define APART    30 /* frames */

#ifdef DROP_CONTEXT
#define KEEP     false
#define RESETS   (RESTARTS + 1)
#define DESTROYS RESTARTS
#else
#define KEEP     true
#define RESETS   1
#define DESTROYS 0
#endif

#define CORE_GL_FRAMEBUFFER       0x8D40
#define CORE_GL_COLOR_ATTACHMENT0 0x8CE0
#define CORE_GL_COLOR_BUFFER_BIT  0x00004000
#define CORE_GL_TEXTURE_2D        0x0DE1
#define CORE_GL_RGBA              0x1908
#define CORE_GL_RGBA8             0x8058
#define CORE_GL_UNSIGNED_BYTE     0x1401

#ifndef APIENTRY
#define APIENTRY
#endif

typedef void (APIENTRY *core_uint2_t)(unsigned a, unsigned b);
typedef void (APIENTRY *core_gen_t)(int n, unsigned *names);
typedef void (APIENTRY *core_viewport_t)(int x, int y, int w, int h);
typedef void (APIENTRY *core_clear_color_t)(float r, float g, float b, float a);
typedef void (APIENTRY *core_clear_t)(unsigned mask);
typedef void (APIENTRY *core_tex_image_t)(unsigned target, int level, int ifmt,
      int w, int h, int border, unsigned fmt, unsigned type, const void *px);
typedef void (APIENTRY *core_fb_texture_t)(unsigned target, unsigned at,
      unsigned textarget, unsigned tex, int level);
typedef void (APIENTRY *core_read_pixels_t)(int x, int y, int w, int h,
      unsigned fmt, unsigned type, void *px);

static retro_video_refresh_t video_cb;
static retro_environment_t   environ_cb;
static struct retro_hw_render_callback hw;

static core_uint2_t       core_bind_framebuffer;
static core_uint2_t       core_bind_texture;
static core_viewport_t    core_viewport;
static core_clear_color_t core_clear_color;
static core_clear_t       core_clear;
static core_read_pixels_t core_read_pixels;

static const unsigned char colour[4] = { 17, 130, 201, 255 };
static unsigned own_fbo, own_tex;
static unsigned resets, destroys, restarts, frames, wrong;
static int have_context, done;

#define CORE_PROC(type, name) ((type)hw.get_proc_address(name))

static void context_reset(void)
{
   resets++;
   core_bind_framebuffer = CORE_PROC(core_uint2_t,       "glBindFramebuffer");
   core_bind_texture     = CORE_PROC(core_uint2_t,       "glBindTexture");
   core_viewport         = CORE_PROC(core_viewport_t,    "glViewport");
   core_clear_color      = CORE_PROC(core_clear_color_t, "glClearColor");
   core_clear            = CORE_PROC(core_clear_t,       "glClear");
   core_read_pixels      = CORE_PROC(core_read_pixels_t, "glReadPixels");
   CORE_PROC(core_gen_t, "glGenTextures")(1, &own_tex);
   core_bind_texture(CORE_GL_TEXTURE_2D, own_tex);
   CORE_PROC(core_tex_image_t, "glTexImage2D")(CORE_GL_TEXTURE_2D, 0,
         CORE_GL_RGBA8, 1, 1, 0, CORE_GL_RGBA, CORE_GL_UNSIGNED_BYTE, colour);
   core_bind_texture(CORE_GL_TEXTURE_2D, 0);
   CORE_PROC(core_gen_t, "glGenFramebuffers")(1, &own_fbo);
   core_bind_framebuffer(CORE_GL_FRAMEBUFFER, own_fbo);
   CORE_PROC(core_fb_texture_t, "glFramebufferTexture2D")(CORE_GL_FRAMEBUFFER,
         CORE_GL_COLOR_ATTACHMENT0, CORE_GL_TEXTURE_2D, own_tex, 0);
   core_bind_framebuffer(CORE_GL_FRAMEBUFFER, 0);
   have_context = 1;
}

static void context_destroy(void)
{
   if (!done)
      destroys++;
   have_context = 0;
}

static void fill_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->timing.fps            = 60.0;
   info->timing.sample_rate    = 48000.0;
   info->geometry.base_width   = W;
   info->geometry.base_height  = H;
   info->geometry.max_width    = W * (1 + (restarts & 1));
   info->geometry.max_height   = H * (1 + (restarts & 1));
   info->geometry.aspect_ratio = (float)W / (float)H;
}

void retro_run(void)
{
   unsigned char seen[4] = { 0, 0, 0, 0 };

   if (!have_context || done)
   {
      video_cb(NULL, W, H, 0);
      return;
   }
   if (++frames % APART == 0)
   {
      if (restarts < RESTARTS)
      {
         struct retro_system_av_info info;
         restarts++;
         fill_av_info(&info);
         environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
         return;
      }
      done = 1;
      printf("\n%s gl_context_restart: %u restarts, context_reset %u times, "
            "context_destroy %u times, the texture wrong on %u frames\n",
            resets == RESETS && destroys == DESTROYS && !wrong ? "PASS" : "FAIL",
            restarts, resets, destroys, wrong);
      fflush(stdout);
      environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
      return;
   }
   core_bind_framebuffer(CORE_GL_FRAMEBUFFER, own_fbo);
   core_read_pixels(0, 0, 1, 1, CORE_GL_RGBA, CORE_GL_UNSIGNED_BYTE, seen);
   if (memcmp(seen, colour, sizeof(seen)))
      wrong++;
   core_bind_framebuffer(CORE_GL_FRAMEBUFFER,
         (unsigned)hw.get_current_framebuffer());
   core_viewport(0, 0, W, H);
   core_clear_color(0.2f, 0.6f, 0.8f, 1.0f);
   core_clear(CORE_GL_COLOR_BUFFER_BIT);
   video_cb(RETRO_HW_FRAME_BUFFER_VALID, W, H, 0);
}

bool retro_load_game(const struct retro_game_info *game)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   (void)game;
   environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
   memset(&hw, 0, sizeof(hw));
   hw.context_type    = RETRO_HW_CONTEXT_OPENGL_CORE;
   hw.version_major   = 3;
   hw.version_minor   = 2;
   hw.cache_context   = KEEP;
   hw.context_reset   = context_reset;
   hw.context_destroy = context_destroy;
   return environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw);
}

void retro_set_environment(retro_environment_t cb)
{
   bool no_content = true;
   environ_cb      = cb;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_content);
}

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "gl_context_restart";
   info->library_version  = "1";
   info->valid_extensions = "";
}

void retro_get_system_av_info(struct retro_system_av_info *info) { fill_av_info(info); }
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { (void)cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }
void retro_set_controller_port_device(unsigned port, unsigned device) { (void)port; (void)device; }
void retro_init(void) { }
void retro_deinit(void) { }
void retro_reset(void) { }
void retro_unload_game(void) { }
unsigned retro_api_version(void) { return RETRO_API_VERSION; }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t num) { (void)type; (void)info; (void)num; return false; }
size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t size) { (void)data; (void)size; return false; }
bool retro_unserialize(const void *data, size_t size) { (void)data; (void)size; return false; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned index, bool enabled, const char *code) { (void)index; (void)enabled; (void)code; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
