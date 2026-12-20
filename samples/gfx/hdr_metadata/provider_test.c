#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include "../../../gfx/video_hdr_metadata.h"

#define CHECK(x) do { if (!(x)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct
{
   struct { float video_hdr_paper_white_nits; } floats;
   struct { unsigned video_hdr_expand_gamut; } uints;
   struct { char video_driver[32]; } arrays;
} settings_t;
static settings_t settings;
static bool active;
static bool configured_10bit;
static settings_t *config_get_ptr(void) { return &settings; }
static void *video_driver_get_ptr(void) { return active ? &settings : NULL; }
static bool video_driver_supports_10bit_source(void) { return configured_10bit; }
static video_hdr_values_t wanted;
static void video_driver_hdr_main_wanted(video_hdr_values_t *out) { *out = wanted; }
/* The running driver's values, when a check gives them their own */
static video_hdr_values_t running;
static bool running_own;
static void video_driver_hdr_main_now(video_hdr_values_t *out)
{
   *out = running_own ? running : wanted;
}
#define HAVE_D3D11
#define HAVE_D3D12
#define HAVE_VULKAN
#define HAVE_OPENGL_CORE
#define HAVE_GLSL
static retro_atomic_int_t video_hdr_display_found;
static retro_atomic_int_t video_hdr_output_mode;
unsigned video_driver_hdr_display(void);
static bool string_is_equal(const char *a, const char *b)
{
   return a && b && strcmp(a, b) == 0;
}
#include "fp16.inc"
static float video_driver_get_hdr_max_nits(void) { return 600.0f; }

#include "provider.inc"

static struct
{
   retro_atomic_int_t hdr_main_read;
   video_hdr_values_t hdr_main;
} video_driver_st;
#include "hdr_values.inc"

static unsigned main_outcome;
static void video_driver_set_hdr_main_outcome(unsigned word)
{
   main_outcome = word;
}

static unsigned video_driver_get_disp_flags(void) { return 0; }

#define VIDEO_FLAG_HDR_SUPPORT 1
static void report_wayland_sdr(void)
{
   struct { struct { unsigned flags; } color; } output = {{0}}, *wl = &output;
#define WL_COLOR_FP16 1
#include "wayland_outcome.inc"
#undef WL_COLOR_FP16
}

static void report_drm_sdr(void)
{
   struct { bool hdr10; bool hdr_capable; } output = {false, false}, *drm = &output;
#include "drm_outcome.inc"
}

static void check_reporting_does_not_enable_hdr_restarts(void)
{
   bool wayland_read, drm_read;
   video_driver_st.hdr_main.mode = 1;
   retro_atomic_store_release_int(&video_driver_st.hdr_main_read, 0);
   report_wayland_sdr();
   wayland_read = retro_atomic_load_acquire_int(&video_driver_st.hdr_main_read);
   CHECK(VIDEO_HDR_OUTCOME_ASKED(main_outcome) == 1);
   CHECK(VIDEO_HDR_OUTCOME_MADE(main_outcome) == 0);
   CHECK(VIDEO_HDR_OUTCOME_REASON(main_outcome, 1) == VIDEO_HDR_REASON_NOT_SUPPORTED);

   retro_atomic_store_release_int(&video_driver_st.hdr_main_read, 0);
   main_outcome = 0;
   report_drm_sdr();
   drm_read = retro_atomic_load_acquire_int(&video_driver_st.hdr_main_read);
   CHECK(VIDEO_HDR_OUTCOME_ASKED(main_outcome) == 1);
   CHECK(VIDEO_HDR_OUTCOME_MADE(main_outcome) == 0);
   CHECK(VIDEO_HDR_OUTCOME_REASON(main_outcome, 1) == VIDEO_HDR_REASON_DISPLAY_SDR);
   CHECK(!wayland_read && !drm_read);

   CHECK(video_driver_hdr_main()->mode == 1);
   CHECK(retro_atomic_load_acquire_int(&video_driver_st.hdr_main_read));
}

typedef unsigned UINT;
typedef unsigned short UINT16;
typedef int DXGI_COLOR_SPACE_TYPE;
enum dxgi_swapchain_bit_depth { DXGI_SWAPCHAIN_BIT_DEPTH_10 = 10 };
#define DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 12
#define DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 1
#define DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 0
#define DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT 1
#define DXGI_HDR_METADATA_TYPE_NONE 0
#define DXGI_HDR_METADATA_TYPE_HDR10 1
#ifndef FAILED
#define FAILED(x) ((x) < 0)
#endif
#ifndef SUCCEEDED
#define SUCCEEDED(x) ((x) >= 0)
#endif
#define RARCH_ERR(x) ((void)(x))
typedef struct
{
   float red_x, red_y, green_x, green_y, blue_x, blue_y, white_x, white_y;
} display_chromaticities_t;
typedef struct
{
   UINT16 RedPrimary[2], GreenPrimary[2], BluePrimary[2], WhitePoint[2];
   UINT MaxMasteringLuminance, MinMasteringLuminance;
   UINT16 MaxContentLightLevel, MaxFrameAverageLightLevel;
} DXGI_HDR_METADATA_HDR10;
struct chain;
typedef struct chain *DXGISwapChain;
struct vtable
{
   int (*SetHDRMetaData)(DXGISwapChain, unsigned, unsigned, const void *);
   int (*CheckColorSpaceSupport)(DXGISwapChain, int, unsigned *);
   int (*SetColorSpace1)(DXGISwapChain, int);
};
struct chain
{
   const struct vtable *lpVtbl;
   unsigned calls;
   unsigned type;
   bool fail;
   bool have_v3;
   bool support;
   bool color_fail;
   int color_space;
   DXGI_HDR_METADATA_HDR10 metadata;
};
static const int libretro_IID_IDXGISwapChain3 = 3;
static const int libretro_IID_IDXGISwapChain4 = 4;
static bool dxgi_swapchain_implements(DXGISwapChain chain, const int *iid)
{ return chain && (*iid == 4 || (*iid == 3 && chain->have_v3)); }
static int check_space(DXGISwapChain chain, int space, unsigned *support)
{
   (void)space;
   *support = chain->support ? DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT : 0;
   return 0;
}
static int set_space(DXGISwapChain chain, int space)
{
   if (chain->color_fail)
      return -1;
   chain->color_space = space;
   return 0;
}
static int submit(DXGISwapChain chain, unsigned type, unsigned size, const void *data)
{
   chain->calls++;
   if (chain->fail)
      return -1;
   chain->type = type;
   if (type == DXGI_HDR_METADATA_TYPE_HDR10)
   {
      CHECK(size == sizeof(chain->metadata));
      memcpy(&chain->metadata, data, size);
   }
   else
      CHECK(!size && !data);
   return 0;
}
#include "dxgi.inc"

/* The word dxgi_hdr_outcome_publish() gives the main window */
static unsigned outcome_of(bool hdr_on, int wanted, int made,
      unsigned asked)
{
   main_outcome = 0;
   dxgi_hdr_outcome_publish(hdr_on, wanted, made, asked);
   return main_outcome;
}

static void publish(void *unused)
{
   unsigned i;
   (void)unused;
   for (i = 0; i < 100000; i++)
      video_driver_set_hdr_output_mode(i % 3);
}

static void submit_thread(void *data)
{
   unsigned i;
   for (i = 0; i < 10000; i++)
      dxgi_set_hdr_metadata((DXGISwapChain)data, true,
            DXGI_SWAPCHAIN_BIT_DEPTH_10, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
            1000.0f, 0.001f, 800.0f, 400.0f, 0.0f);
}

int main(void)
{
   struct retro_hdr_metadata hdr;
   static const struct vtable table = { submit, check_space, set_space };
   struct chain a, b;
   sthread_t *worker;
   unsigned i;
   int cached_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
   check_reporting_does_not_enable_hdr_restarts();
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   a.lpVtbl = b.lpVtbl = &table;
   a.have_v3 = a.support = true;
   settings.floats.video_hdr_paper_white_nits = 203.0f;
   wanted.paper_white_nits = 350.0f;
   settings.uints.video_hdr_expand_gamut = 2;
   configured_10bit = true;
   hdr.version = 1;
   hdr.size = sizeof(hdr);
   video_driver_set_hdr_output_mode(1);
   CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr));
   CHECK(hdr.output_mode == 0 && (hdr.source_formats & RETRO_HDR_SOURCE_FORMAT_HDR10_2101010));
   CHECK(hdr.source_formats == RETRO_HDR_SOURCE_FORMAT_HDR10_2101010);
   /* The main window's display's, not Video > HDR's */
   CHECK(hdr.paper_white_nits == 350.0f);
   wanted.mode = 2;
   strcpy(settings.arrays.video_driver, "d3d12");
   CHECK(video_driver_supports_fp16_source());
   CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr));
   CHECK(hdr.source_formats == (RETRO_HDR_SOURCE_FORMAT_HDR10_2101010
            | RETRO_HDR_SOURCE_FORMAT_SCRGB_RGBA16F));
   /* A display found SDR takes no HDR frames from a core */
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_SDR);
   CHECK(!video_driver_supports_fp16_source());
   CHECK(!video_driver_hdr10_source_allowed());
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_HDR);
   CHECK(video_driver_supports_fp16_source());
   CHECK(video_driver_hdr10_source_allowed());
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_UNKNOWN);
   CHECK(video_driver_supports_fp16_source());
   CHECK(video_driver_hdr10_source_allowed());
   wanted.mode = 0;
   CHECK(!video_driver_hdr10_source_allowed());
   active = true;
   retro_atomic_store_release_int(&video_hdr_source_10bpc, 1);
   CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr));
   CHECK(hdr.output_mode == 1 && !(hdr.source_formats & RETRO_HDR_SOURCE_FORMAT_HDR10_2101010));
   retro_atomic_store_release_int(&video_hdr_source_10bpc, 2);
   worker = sthread_create(publish, NULL);
   CHECK(worker);
   for (i = 0; i < 100000; i++)
   {
      CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr));
      CHECK(hdr.output_mode <= 2 && (hdr.source_formats & RETRO_HDR_SOURCE_FORMAT_HDR10_2101010));
      CHECK(hdr.passthrough == (hdr.output_mode != 0));
      CHECK(hdr.transfer_function == (hdr.output_mode == 1 ? 16u
               : (hdr.output_mode == 2 ? 8u : 0u)));
   }
   sthread_join(worker);
   wanted.mode = 2;
   video_driver_set_hdr_output_mode(1);
   CHECK(!video_driver_supports_fp16_source());
   video_driver_set_hdr_output_mode(2);
   CHECK(video_driver_supports_fp16_source());
   strcpy(settings.arrays.video_driver, "d3d11");
   CHECK(video_driver_supports_fp16_source());
   strcpy(settings.arrays.video_driver, "vulkan");
   CHECK(video_driver_supports_fp16_source());
   strcpy(settings.arrays.video_driver, "glcore");
   CHECK(video_driver_supports_fp16_source());
   strcpy(settings.arrays.video_driver, "sdl2");
   CHECK(!video_driver_supports_fp16_source());
   /* SET_PIXEL_FORMAT answers for the session a core starts, the mode
    * asked; GET_HDR_METADATA for the one running */
   strcpy(settings.arrays.video_driver, "vulkan");
   running_own  = true;
   wanted.mode  = 1;
   running.mode = 2;
   CHECK(!video_driver_supports_fp16_source());
   CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr));
   CHECK(hdr.source_formats & RETRO_HDR_SOURCE_FORMAT_SCRGB_RGBA16F);
   wanted.mode  = 2;
   running.mode = 1;
   CHECK(video_driver_supports_fp16_source());
   CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr));
   CHECK(!(hdr.source_formats & RETRO_HDR_SOURCE_FORMAT_SCRGB_RGBA16F));
   running_own = false;
   wanted.mode = 0;

   video_driver_set_hdr_output_mode(0);
   CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr));
   CHECK(!hdr.output_mode && !hdr.passthrough);

   {
      struct retro_display_metadata display;
      memset(&display, 0, sizeof(display));
      display.version = 1;
      display.size    = sizeof(display);
      CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_DISPLAY_METADATA, &display));
      CHECK(!display.geo.native_width && !display.geo.native_height);
      video_driver_set_display_geometry((1920u << 16) | 1080u, (527u << 16) | 296u);
      CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_DISPLAY_METADATA, &display));
      CHECK(display.geo.native_width == 1920 && display.geo.native_height == 1080);
      CHECK(display.geo.width_mm == 527 && display.geo.height_mm == 296);
      /* One axis alone, or a half past the sign bit, is unknown */
      video_driver_set_display_geometry(1080u, (527u << 16));
      CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_DISPLAY_METADATA, &display));
      CHECK(!display.geo.native_width && !display.geo.native_height);
      CHECK(!display.geo.width_mm && !display.geo.height_mm);
      video_driver_set_display_geometry((0x8000u << 16) | 1080u, 0);
      CHECK(video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_DISPLAY_METADATA, &display));
      CHECK(!display.geo.native_width && !display.geo.native_height);
      video_driver_set_display_geometry(0, 0);
   }

   dxgi_swapchain_color_space(&a, &cached_space,
         DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
   CHECK(a.color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
   CHECK(retro_atomic_load_acquire_int(&video_hdr_output_mode) == 1);
   a.color_fail = true;
   dxgi_swapchain_color_space(&a, &cached_space,
         DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
   CHECK(retro_atomic_load_acquire_int(&video_hdr_output_mode) == 1);
   CHECK(cached_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
   a.color_fail = false;
   a.support = false;
   dxgi_swapchain_color_space(&a, &cached_space,
         DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
   CHECK(retro_atomic_load_acquire_int(&video_hdr_output_mode) == 1);
   a.support = true;
   dxgi_swapchain_color_space(&a, &cached_space,
         DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
   CHECK(retro_atomic_load_acquire_int(&video_hdr_output_mode) == 2);
   dxgi_swapchain_color_space(&a, &cached_space,
         DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
   CHECK(retro_atomic_load_acquire_int(&video_hdr_output_mode) == 0);
   a.have_v3 = false;
   dxgi_swapchain_color_space(&a, &cached_space,
         DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
   CHECK(retro_atomic_load_acquire_int(&video_hdr_output_mode) == 0);

   /* Identical metadata must reach both swapchains, including after reset. */
   submit_thread(&a);
   submit_thread(&b);
   CHECK(a.calls > 0 && b.calls > 0);
   worker = sthread_create(submit_thread, &a);
   CHECK(worker);
   submit_thread(&b);
   sthread_join(worker);
   CHECK(a.calls > 0 && b.calls > 0);
   CHECK(a.metadata.MaxContentLightLevel == 800);
   CHECK(b.metadata.MaxFrameAverageLightLevel == 400);
   dxgi_set_hdr_metadata(&b, true, DXGI_SWAPCHAIN_BIT_DEPTH_10, 0,
         1000, 0, 800, 400, 0);
   CHECK(b.type == DXGI_HDR_METADATA_TYPE_NONE);
   dxgi_set_hdr_metadata(&b, true, DXGI_SWAPCHAIN_BIT_DEPTH_10,
         DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, 1000, 0, 800, 400, 600);
   CHECK(b.type == DXGI_HDR_METADATA_TYPE_HDR10);
   CHECK(b.metadata.MaxContentLightLevel == 600);
   CHECK(b.metadata.MaxFrameAverageLightLevel == 400);

   /* Windows HDR off on the window's display */
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_SDR);
   CHECK(outcome_of(false, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
            DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 1)
         == video_hdr_outcome_table(0, 1, 1, 2,
            VIDEO_HDR_REASON_DISPLAY_SDR));
   CHECK(outcome_of(false, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
            DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 0)
         == video_hdr_outcome_table(0, 0, 1, 2,
            VIDEO_HDR_REASON_DISPLAY_SDR));
   /* No IDXGIOutput6 to ask */
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_UNKNOWN);
   CHECK(outcome_of(false, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
            DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 1)
         == video_hdr_outcome_table(0, 1, 1, 2,
            VIDEO_HDR_REASON_NOT_SUPPORTED));
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_HDR);
   /* A colour space the chain did not take */
   CHECK(outcome_of(true, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
            DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 1)
         == video_hdr_outcome_table(0, 1, 1, 2,
            VIDEO_HDR_REASON_NOT_SUPPORTED));
   CHECK(outcome_of(true, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709,
            DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, 2)
         == video_hdr_outcome_table(1, 2, 1, 2,
            VIDEO_HDR_REASON_NOT_SUPPORTED));
   CHECK(outcome_of(true, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
            DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, 1)
         == video_hdr_outcome_table(1, 1, 1, 2, VIDEO_HDR_REASON_NONE));
   CHECK(outcome_of(true, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709,
            DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, 2)
         == video_hdr_outcome_table(2, 2, 1, 2, VIDEO_HDR_REASON_NONE));
   CHECK(outcome_of(true, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
            DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, 0)
         == video_hdr_outcome_table(0, 0, 1, 2, VIDEO_HDR_REASON_NONE));
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_UNKNOWN);
   puts("PASS: shipping provider publication and independent DXGI metadata ownership");
   return 0;
}
