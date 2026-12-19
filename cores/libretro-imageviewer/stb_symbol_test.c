/* Load a PNG through the standalone libretro core from a host that
 * exports its own stb_image entry points, as a frontend linked against
 * a library carrying a private stb_image does. The core has to decode
 * with the copy it was built with. */
#include <libretro.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

typedef void (*set_environment_t)(retro_environment_t);
typedef void (*set_video_refresh_t)(retro_video_refresh_t);
typedef void (*set_input_poll_t)(retro_input_poll_t);
typedef void (*set_input_state_t)(retro_input_state_t);
typedef void (*void_fn_t)(void);
typedef bool (*load_game_t)(const struct retro_game_info*);

/* 8x8 RGB, one colour */
static const unsigned char png[] = {
   0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
   0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x08,
   0x08, 0x02, 0x00, 0x00, 0x00, 0x4b, 0x6d, 0x29, 0xdc, 0x00, 0x00, 0x00,
   0x11, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0xd0, 0xa8, 0x38, 0x81,
   0x15, 0x31, 0x0c, 0x2d, 0x09, 0x00, 0x02, 0xd5, 0x5a, 0x01, 0xb9, 0x7e,
   0xe4, 0xb3, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42,
   0x60, 0x82
};

static unsigned host_calls;
static unsigned frame_count;
static unsigned frame_width;
static unsigned frame_height;

/* The host's stb_image: reaching any of these is the failure. */
int stbi_info_from_memory(const unsigned char *buf, int len,
      int *x, int *y, int *comp)
{
   (void)buf; (void)len; (void)x; (void)y; (void)comp;
   host_calls++;
   return 0;
}

unsigned char *stbi_load_from_memory(const unsigned char *buf, int len,
      int *x, int *y, int *comp, int req_comp)
{
   (void)buf; (void)len; (void)x; (void)y; (void)comp; (void)req_comp;
   host_calls++;
   return NULL;
}

void stbi_image_free(void *data)
{
   (void)data;
   host_calls++;
}

const char *stbi_failure_reason(void)
{
   host_calls++;
   return "host";
}

static bool environment(unsigned cmd, void *data)
{
   (void)data;
   return cmd == RETRO_ENVIRONMENT_SET_PIXEL_FORMAT ||
          cmd == RETRO_ENVIRONMENT_SET_GEOMETRY;
}

static void poll_input(void) {}

static int16_t input(unsigned port, unsigned device, unsigned index,
      unsigned id)
{
   (void)port; (void)device; (void)index; (void)id;
   return 0;
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   (void)pitch;
   if (!data)
      return;
   frame_width  = w;
   frame_height = h;
   frame_count++;
}

/* dlsym() hands back an object pointer; ISO C has no cast from that to
 * a function pointer, so the address is copied across. */
static int core_sym(void *core, const char *name, void *fn, size_t len)
{
   void *sym = dlsym(core, name);
   if (!sym || len != sizeof(sym))
      return 0;
   memcpy(fn, &sym, len);
   return 1;
}

int main(int argc, char **argv)
{
   set_environment_t set_environment;
   set_video_refresh_t set_video_refresh;
   set_input_poll_t set_input_poll;
   set_input_state_t set_input_state;
   void_fn_t core_init, core_run, core_unload, core_deinit;
   load_game_t load_game;
   struct retro_game_info game;
   void *core;
   FILE *f;
   int ok;
   int loaded;

   if (argc != 3)
      return 1;

   f = fopen(argv[2], "wb");
   if (!f)
      return 1;
   ok = fwrite(png, 1, sizeof(png), f) == sizeof(png);
   if (fclose(f) != 0 || !ok)
      return 1;

   core = dlopen(argv[1], RTLD_NOW);
   if (!core)
   {
      fprintf(stderr, "stb symbol test: %s\n", dlerror());
      return 1;
   }

   if (  !core_sym(core, "retro_set_environment",
            &set_environment, sizeof(set_environment))
      || !core_sym(core, "retro_set_video_refresh",
            &set_video_refresh, sizeof(set_video_refresh))
      || !core_sym(core, "retro_set_input_poll",
            &set_input_poll, sizeof(set_input_poll))
      || !core_sym(core, "retro_set_input_state",
            &set_input_state, sizeof(set_input_state))
      || !core_sym(core, "retro_init", &core_init, sizeof(core_init))
      || !core_sym(core, "retro_load_game", &load_game, sizeof(load_game))
      || !core_sym(core, "retro_run", &core_run, sizeof(core_run))
      || !core_sym(core, "retro_unload_game",
            &core_unload, sizeof(core_unload))
      || !core_sym(core, "retro_deinit", &core_deinit, sizeof(core_deinit)))
   {
      fprintf(stderr, "stb symbol test: core entry points missing\n");
      return 1;
   }

   memset(&game, 0, sizeof(game));
   game.path = argv[2];

   set_environment(environment);
   set_input_poll(poll_input);
   set_input_state(input);
   set_video_refresh(video);
   core_init();
   loaded = load_game(&game) ? 1 : 0;
   if (loaded)
   {
      core_run();
      core_unload();
   }
   core_deinit();
   dlclose(core);

   ok = loaded && !host_calls && frame_count
      && frame_width == 8 && frame_height == 8;
   if (!ok)
      fprintf(stderr,
            "stb symbol test failed: loaded=%d host stb_image calls=%u "
            "frames=%u size=%ux%u\n",
            loaded, host_calls, frame_count, frame_width, frame_height);
   return ok ? 0 : 1;
}
