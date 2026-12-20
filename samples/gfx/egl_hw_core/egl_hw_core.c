/* A minimal OpenGL hardware core for egl_hw_core_test.py.
 *
 * It asks for a hardware context, and from then on does what any such
 * core does: reads the GL version in context_reset, and every frame
 * binds the frontend's framebuffer, clears it to one colour and hands
 * it over.  It links no GL library - every entry point comes from the
 * frontend's get_proc_address - and it does not crash when it is given
 * no context: it says so on stderr, which is what the test looks for.
 *
 * EGL_HW_CORE_MESS leaves state behind after the frame, as cores that
 * draw in the frontend's context do; the frontend must still show it.
 *
 * A real core is less polite.  Its first glGetString returns NULL and
 * it dereferences that, which is how this was found: on EGL the
 * threaded wrapper's ring bound the core's context to the window
 * surface the video thread already held, eglMakeCurrent refused, and
 * every hardware core on Android died in its renderer's init. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libretro.h>

#define W 64
#define H 48

#define CORE_GL_VERSION           0x1F02
#define CORE_GL_FRAMEBUFFER       0x8D40
#define CORE_GL_COLOR_BUFFER_BIT  0x00004000
#define CORE_GL_TEXTURE_2D        0x0DE1
#define CORE_GL_TEXTURE0          0x84C0
#define CORE_GL_TEXTURE3          0x84C3
#define CORE_GL_RGBA              0x1908
#define CORE_GL_UNSIGNED_BYTE     0x1401
#define CORE_GL_FRONT_AND_BACK    0x0408
#define CORE_GL_LINE              0x1B01
#define CORE_GL_RASTERIZER_DISCARD 0x8C89
#define CORE_GL_COLOR_LOGIC_OP    0x0BF2
#define CORE_GL_CLEAR             0x1500
#define CORE_GL_FRAMEBUFFER_SRGB  0x8DB9
#define CORE_GL_UNPACK_ROW_LENGTH 0x0CF2
#define CORE_GL_VERTEX_SHADER     0x8B31
#define CORE_GL_FRAGMENT_SHADER   0x8B30

/* EGL_HW_CORE_MESS: state the core leaves behind after its frame, as real
 * cores do when they share the frontend's context. */
#define MESS_COLORMASK 0x01
#define MESS_TEXUNIT   0x02
#define MESS_POLYMODE  0x04
#define MESS_DISCARD   0x08
#define MESS_LOGICOP   0x10
#define MESS_SRGB      0x20
#define MESS_ROWLEN    0x40
#define MESS_PROGRAM   0x80

typedef const unsigned char *(*core_get_string_t)(unsigned name);
typedef void (*core_bind_framebuffer_t)(unsigned target, unsigned fbo);
typedef void (*core_viewport_t)(int x, int y, int w, int h);
typedef void (*core_clear_color_t)(float r, float g, float b, float a);
typedef void (*core_clear_t)(unsigned mask);
typedef void (*core_enum_t)(unsigned e);
typedef void (*core_enum2_t)(unsigned a, unsigned b);
typedef void (*core_mask4_t)(unsigned char r, unsigned char g,
      unsigned char b, unsigned char a);
typedef void (*core_gen_t)(int n, unsigned *names);
typedef void (*core_tex_image_t)(unsigned target, int level, int ifmt,
      int w, int h, int border, unsigned fmt, unsigned type, const void *px);
typedef void (*core_pixel_store_t)(unsigned pname, int param);
typedef unsigned (*core_create_shader_t)(unsigned type);
typedef void (*core_shader_source_t)(unsigned sh, int n,
      const char *const *src, const int *len);
typedef unsigned (*core_create_program_t)(void);
typedef void (*core_uint_t)(unsigned name);
typedef void (*core_uint2_t)(unsigned a, unsigned b);

static retro_video_refresh_t video_cb;
static retro_environment_t   environ_cb;
static struct retro_hw_render_callback hw;
static int have_context;

static core_bind_framebuffer_t core_bind_framebuffer;
static core_viewport_t         core_viewport;
static core_clear_color_t      core_clear_color;
static core_clear_t            core_clear;
/* EGL_HW_CORE_CACHE_FBO=1: the framebuffer is asked for once, here, and
 * bound every frame after, as GLideN64's glsm does (#19727). */
static int                     cache_fbo;
static unsigned                cached_fbo;
static int                     dupe_odd;
static unsigned                runs;
static unsigned                mess;
static unsigned                mess_program;

static struct
{
   core_enum_t           enable;
   core_enum_t           disable;
   core_mask4_t          color_mask;
   core_enum_t           active_texture;
   core_enum2_t          bind_texture;
   core_enum2_t          polygon_mode;
   core_enum_t           logic_op;
   core_pixel_store_t    pixel_store;
   core_uint_t           use_program;
} gl_mess;

static const struct { const char *name; unsigned bit; } mess_names[] = {
   { "colormask", MESS_COLORMASK },
   { "texunit",   MESS_TEXUNIT   },
   { "polymode",  MESS_POLYMODE  },
   { "discard",   MESS_DISCARD   },
   { "logicop",   MESS_LOGICOP   },
   { "srgb",      MESS_SRGB      },
   { "rowlen",    MESS_ROWLEN    },
   { "program",   MESS_PROGRAM   }
};

static unsigned mess_parse(const char *list)
{
   unsigned i, bits = 0;
   if (!list)
      return 0;
   for (i = 0; i < sizeof(mess_names) / sizeof(mess_names[0]); i++)
      if (!strcmp(list, "all") || strstr(list, mess_names[i].name))
         bits |= mess_names[i].bit;
   return bits;
}

#define CORE_PROC(type, name) ((type)hw.get_proc_address(name))

/* A red texture on unit 0 and a program that draws red: what the
 * frontend shows if it draws with them. */
static void mess_setup(void)
{
   static const unsigned char red[4] = { 255, 0, 0, 255 };
   static const char *vs = "void main() { gl_Position = ftransform(); }";
   static const char *fs = "void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }";

   gl_mess.enable         = CORE_PROC(core_enum_t,        "glEnable");
   gl_mess.disable        = CORE_PROC(core_enum_t,        "glDisable");
   gl_mess.color_mask     = CORE_PROC(core_mask4_t,       "glColorMask");
   gl_mess.active_texture = CORE_PROC(core_enum_t,        "glActiveTexture");
   gl_mess.bind_texture   = CORE_PROC(core_enum2_t,       "glBindTexture");
   gl_mess.polygon_mode   = CORE_PROC(core_enum2_t,       "glPolygonMode");
   gl_mess.logic_op       = CORE_PROC(core_enum_t,        "glLogicOp");
   gl_mess.pixel_store    = CORE_PROC(core_pixel_store_t, "glPixelStorei");
   gl_mess.use_program    = CORE_PROC(core_uint_t,        "glUseProgram");

   if (mess & MESS_TEXUNIT)
   {
      unsigned tex = 0;
      CORE_PROC(core_gen_t, "glGenTextures")(1, &tex);
      gl_mess.active_texture(CORE_GL_TEXTURE0);
      gl_mess.bind_texture(CORE_GL_TEXTURE_2D, tex);
      CORE_PROC(core_tex_image_t, "glTexImage2D")(CORE_GL_TEXTURE_2D, 0,
            CORE_GL_RGBA, 1, 1, 0, CORE_GL_RGBA, CORE_GL_UNSIGNED_BYTE, red);
   }
   if (mess & MESS_PROGRAM)
   {
      core_create_shader_t create = CORE_PROC(core_create_shader_t, "glCreateShader");
      core_shader_source_t source = CORE_PROC(core_shader_source_t, "glShaderSource");
      core_uint_t          compile = CORE_PROC(core_uint_t, "glCompileShader");
      core_uint2_t         attach  = CORE_PROC(core_uint2_t, "glAttachShader");
      unsigned             v       = create(CORE_GL_VERTEX_SHADER);
      unsigned             f       = create(CORE_GL_FRAGMENT_SHADER);
      source(v, 1, &vs, NULL);
      source(f, 1, &fs, NULL);
      compile(v);
      compile(f);
      mess_program = CORE_PROC(core_create_program_t, "glCreateProgram")();
      attach(mess_program, v);
      attach(mess_program, f);
      CORE_PROC(core_uint_t, "glLinkProgram")(mess_program);
   }
}

/* What the clear needs: a core sets its own state first */
static void mess_undo(void)
{
   gl_mess.color_mask(1, 1, 1, 1);
   gl_mess.disable(CORE_GL_RASTERIZER_DISCARD);
   gl_mess.disable(CORE_GL_COLOR_LOGIC_OP);
   gl_mess.disable(CORE_GL_FRAMEBUFFER_SRGB);
}

static void mess_leave(void)
{
   if (mess & MESS_COLORMASK)
      gl_mess.color_mask(0, 0, 0, 0);
   if (mess & MESS_TEXUNIT)
      gl_mess.active_texture(CORE_GL_TEXTURE3);
   if (mess & MESS_POLYMODE)
      gl_mess.polygon_mode(CORE_GL_FRONT_AND_BACK, CORE_GL_LINE);
   if (mess & MESS_DISCARD)
      gl_mess.enable(CORE_GL_RASTERIZER_DISCARD);
   if (mess & MESS_LOGICOP)
   {
      gl_mess.enable(CORE_GL_COLOR_LOGIC_OP);
      gl_mess.logic_op(CORE_GL_CLEAR);
   }
   if (mess & MESS_SRGB)
      gl_mess.enable(CORE_GL_FRAMEBUFFER_SRGB);
   if (mess & MESS_ROWLEN)
      gl_mess.pixel_store(CORE_GL_UNPACK_ROW_LENGTH, 7);
   if (mess & MESS_PROGRAM)
      gl_mess.use_program(mess_program);
}

static void context_reset(void)
{
   core_get_string_t get_string =
      (core_get_string_t)hw.get_proc_address("glGetString");
   const unsigned char *version = get_string
      ? get_string(CORE_GL_VERSION) : NULL;

   core_bind_framebuffer = (core_bind_framebuffer_t)
      hw.get_proc_address("glBindFramebuffer");
   core_viewport         = (core_viewport_t)
      hw.get_proc_address("glViewport");
   core_clear_color      = (core_clear_color_t)
      hw.get_proc_address("glClearColor");
   core_clear            = (core_clear_t)
      hw.get_proc_address("glClear");

   have_context = version && core_bind_framebuffer && core_viewport
      && core_clear_color && core_clear;
   if (have_context)
   {
      fprintf(stderr, "[egl_hw_core] context_reset: GL_VERSION \"%s\"\n",
            (const char*)version);
      if (mess)
         mess_setup();
      if (cache_fbo)
      {
         cached_fbo = (unsigned)hw.get_current_framebuffer();
         fprintf(stderr, "[egl_hw_core] context_reset: cached FBO %u\n",
               cached_fbo);
      }
   }
   else
      fprintf(stderr, "[egl_hw_core] context_reset: NO CONTEXT\n");
   fflush(stderr);
}

static void context_destroy(void)
{
   have_context = 0;
}

void retro_set_environment(retro_environment_t cb)
{
   bool no_content = true;
   environ_cb = cb;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_content);
}

void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { (void)cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }
void retro_init(void) { }
void retro_deinit(void) { }
unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "egl_hw_core";
   info->library_version  = "1";
   info->valid_extensions = "";
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->timing.fps            = 60.0;
   info->timing.sample_rate    = 48000.0;
   info->geometry.base_width   = W;
   info->geometry.base_height  = H;
   info->geometry.max_width    = W;
   info->geometry.max_height   = H;
   info->geometry.aspect_ratio = (float)W / (float)H;
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
   (void)port;
   (void)device;
}

void retro_reset(void) { }

void retro_run(void)
{
   if (!have_context)
   {
      video_cb(NULL, W, H, 0);
      return;
   }
   /* Every other frame a dupe, pushed with the context held. */
   if (dupe_odd && (runs++ & 1))
   {
      video_cb(NULL, W, H, 0);
      return;
   }
   core_bind_framebuffer(CORE_GL_FRAMEBUFFER, cache_fbo
         ? cached_fbo : (unsigned)hw.get_current_framebuffer());
   core_viewport(0, 0, W, H);
   /* 51, 153, 204 in a screenshot. */
   core_clear_color(0.2f, 0.6f, 0.8f, 1.0f);
   if (mess)
      mess_undo();
   core_clear(CORE_GL_COLOR_BUFFER_BIT);
   if (mess)
      mess_leave();
   video_cb(RETRO_HW_FRAME_BUFFER_VALID, W, H, 0);
}

bool retro_load_game(const struct retro_game_info *game)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   (void)game;
   environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
   memset(&hw, 0, sizeof(hw));
   cache_fbo          = getenv("EGL_HW_CORE_CACHE_FBO") != NULL;
   dupe_odd           = getenv("EGL_HW_CORE_DUPE") != NULL;
   mess               = mess_parse(getenv("EGL_HW_CORE_MESS"));
   hw.context_type    = RETRO_HW_CONTEXT_OPENGL;
   /* EGL_HW_CORE_GL_CORE=1: a 3.2 core profile, which glcore runs */
   if (getenv("EGL_HW_CORE_GL_CORE"))
   {
      hw.context_type  = RETRO_HW_CONTEXT_OPENGL_CORE;
      hw.version_major = 3;
      hw.version_minor = 2;
      mess            &= ~MESS_PROGRAM;
   }
   hw.context_reset   = context_reset;
   hw.context_destroy = context_destroy;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw))
   {
      fprintf(stderr, "[egl_hw_core] SET_HW_RENDER refused\n");
      return false;
   }
   /* EGL_HW_CORE_SHARED=1: asks for a context of its own */
   if (getenv("EGL_HW_CORE_SHARED"))
      environ_cb(RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT, NULL);
   return true;
}

bool retro_load_game_special(unsigned type,
      const struct retro_game_info *info, size_t num)
{
   (void)type;
   (void)info;
   (void)num;
   return false;
}

void retro_unload_game(void) { }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t size) { (void)data; (void)size; return false; }
bool retro_unserialize(const void *data, size_t size) { (void)data; (void)size; return false; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned index, bool enabled, const char *code) { (void)index; (void)enabled; (void)code; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
