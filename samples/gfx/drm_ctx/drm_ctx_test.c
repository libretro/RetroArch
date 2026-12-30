/* The KMS GL context against a scripted libdrm, GBM and EGL.
 *
 * A connector's properties cost a round trip to the kernel each, so
 * the HDR probe looks each one up once at most, and stops at the EDID
 * where the sink takes no HDR10. A mode switch of another size makes a
 * new surface, and the driver's own context must be the one current on
 * it, a core having one or not. The functions are the shipping ones,
 * cut by run.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gbm.h>
#include <xf86drmMode.h>
#include <boolean.h>
#include <string/stdstring.h>

#include "gfx/common/drm_hdr.h"
#include "gfx/common/egl_common.h"
#include "gfx/video_driver.h"
#include "verbosity.h"

#include "shipping_struct.inc"

static unsigned failures;
#define CHECK(c, what) do { if (!(c)) { failures++; \
   printf("FAIL %s\n", what); } } while (0)

/* ---- frontend -------------------------------------------------------- */

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_DBG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
static float peak_nits;
void video_driver_set_display_peak_nits(float nits) { peak_nits = nits; }

static const int g_drm_fd            = 7;
static const uint32_t g_connector_id = 90;
static bool switch_mode;
static bool gfx_ctx_drm_wait_flip(gfx_ctx_drm_data_t *drm, bool block)
{ (void)drm; (void)block; return false; }
static bool gfx_ctx_drm_queue_flip(gfx_ctx_drm_data_t *drm)
{ (void)drm; return true; }

#include "shipping.inc"

/* ---- the connector --------------------------------------------------- */

#define PROPS 7
static const char *const names[PROPS] = { "DPMS", "EDID", "link-status",
   "max bpc", "Colorspace", "HDR_OUTPUT_METADATA", "CRTC_ID" };
static uint64_t values[PROPS] = { 0, 500, 0, 8, 0, 77, 41 };
static bool     has[PROPS];
static bool     bt2020;
static uint8_t  edid[256];
static unsigned lists, lookups, asked[PROPS], alive;

drmModeObjectPropertiesPtr drmModeObjectGetProperties(int fd, uint32_t id,
      uint32_t type)
{
   unsigned i;
   drmModeObjectPropertiesPtr o = (drmModeObjectPropertiesPtr)calloc(1,
         sizeof(*o));
   (void)fd; (void)id; (void)type;
   o->props       = (uint32_t*)calloc(PROPS, sizeof(uint32_t));
   o->prop_values = (uint64_t*)calloc(PROPS, sizeof(uint64_t));
   for (i = 0; i < PROPS; i++)
      if (has[i])
      {
         o->props[o->count_props]         = 100 + i;
         o->prop_values[o->count_props++] = values[i];
      }
   lists++;
   alive++;
   return o;
}
void drmModeFreeObjectProperties(drmModeObjectPropertiesPtr p)
{
   free(p->props);
   free(p->prop_values);
   free(p);
   alive--;
}
drmModePropertyPtr drmModeGetProperty(int fd, uint32_t id)
{
   drmModePropertyPtr p = (drmModePropertyPtr)calloc(1, sizeof(*p));
   (void)fd;
   p->prop_id = id;
   snprintf(p->name, sizeof(p->name), "%s", names[id - 100]);
   if (!strcmp(p->name, "Colorspace"))
   {
      p->count_enums    = 2;
      p->enums          = (struct drm_mode_property_enum*)calloc(2,
            sizeof(*p->enums));
      p->enums[1].value = 9;
      snprintf(p->enums[0].name, sizeof(p->enums[0].name), "Default");
      snprintf(p->enums[1].name, sizeof(p->enums[1].name), "%s",
            bt2020 ? "BT2020_RGB" : "BT709_YCC");
   }
   asked[id - 100]++;
   lookups++;
   alive++;
   return p;
}
void drmModeFreeProperty(drmModePropertyPtr p)
{
   free(p->enums);
   free(p);
   alive--;
}
drmModePropertyBlobPtr drmModeGetPropertyBlob(int fd, uint32_t id)
{
   drmModePropertyBlobPtr b;
   (void)fd;
   if (id != 500)
      return NULL;
   b         = (drmModePropertyBlobPtr)calloc(1, sizeof(*b));
   b->data   = edid;
   b->length = sizeof(edid);
   alive++;
   return b;
}
void drmModeFreePropertyBlob(drmModePropertyBlobPtr p) { free(p); alive--; }

/* A CTA extension with an HDR static metadata block: PQ, 1000 nits */
static void make_edid(bool pq)
{
   memset(edid, 0, sizeof(edid));
   edid[126]     = 1;
   edid[128]     = 0x02;
   edid[128 + 2] = 4 + 5;
   edid[128 + 4] = (7 << 5) | 4;
   edid[128 + 5] = 6;
   edid[128 + 6] = pq ? 4 : 1;
   edid[128 + 8] = 138;
}

static void probe(gfx_ctx_drm_data_t *drm)
{
   memset(drm, 0, sizeof(*drm));
   memset(asked, 0, sizeof(asked));
   lists = lookups = 0;
   gfx_ctx_drm_hdr_probe(drm);
}

static void test_hdr_probe(void)
{
   static gfx_ctx_drm_data_t drm;
   unsigned i;

   for (i = 0; i < PROPS; i++)
      has[i] = true;
   bt2020 = true;
   make_edid(true);
   probe(&drm);
   CHECK(drm.hdr_capable, "an HDR10 sink and connector are capable");
   CHECK(drm.hdr_prop_bpc == 103 && drm.hdr_orig_bpc == 8,
         "max bpc and its value");
   CHECK(drm.hdr_prop_colorspace == 104 && drm.hdr_orig_colorspace == 0
         && drm.hdr_colorspace_bt2020 == 9, "Colorspace and BT2020_RGB");
   CHECK(drm.hdr_prop_metadata == 105 && drm.hdr_orig_metadata == 77,
         "HDR_OUTPUT_METADATA and its value");
   CHECK(peak_nits > 900.0f && peak_nits < 1100.0f, "the sink's peak");
   CHECK(lists == 1, "the property list is read once");
   for (i = 0; i < PROPS; i++)
      CHECK(asked[i] <= (i == 0 ? 2u : 1u), "a property is looked up once");
   CHECK(!asked[6], "nothing is looked up past the last one wanted");

   has[3] = false;
   probe(&drm);
   CHECK(drm.hdr_capable && !drm.hdr_prop_bpc, "max bpc is optional");
   has[3] = true;

   has[5] = false;
   probe(&drm);
   CHECK(!drm.hdr_capable, "no HDR_OUTPUT_METADATA, no HDR10");
   has[5] = true;

   bt2020 = false;
   probe(&drm);
   CHECK(!drm.hdr_capable, "no BT2020_RGB, no HDR10");
   bt2020 = true;

   make_edid(false);
   probe(&drm);
   CHECK(!drm.hdr_capable && lookups == 2, "an SDR sink ends at its EDID");

   values[1] = 0;
   probe(&drm);
   CHECK(!drm.hdr_capable && lookups == 2, "no EDID blob ends there");
   values[1] = 500;

   has[1] = false;
   probe(&drm);
   CHECK(!drm.hdr_capable, "no EDID property, no HDR10");
   CHECK(!alive, "all libdrm gave is given back");
}

/* ---- GBM and EGL ----------------------------------------------------- */

static int ctx_own, ctx_core, surf_old, surf_new, gbm_old, gbm_new, a_bo;
static EGLContext current;
static EGLSurface current_surf, swapped_surf;
static EGLContext swapped_ctx;

struct gbm_surface *gbm_surface_create(struct gbm_device *dev, uint32_t w,
      uint32_t h, uint32_t format, uint32_t flags)
{
   (void)dev; (void)w; (void)h; (void)format; (void)flags;
   return (struct gbm_surface*)&gbm_new;
}
void gbm_surface_destroy(struct gbm_surface *s) { (void)s; }
void gbm_surface_release_buffer(struct gbm_surface *s, struct gbm_bo *b)
{ (void)s; (void)b; }
int gbm_surface_has_free_buffers(struct gbm_surface *s) { (void)s; return 1; }

bool egl_create_surface(egl_ctx_data_t *egl, void *win)
{
   (void)win;
   egl->surf    = (EGLSurface)&surf_new;
   current      = egl->ctx;
   current_surf = egl->surf;
   return true;
}
bool egl_destroy_surface(egl_ctx_data_t *egl)
{
   egl->surf    = EGL_NO_SURFACE;
   current      = EGL_NO_CONTEXT;
   current_surf = EGL_NO_SURFACE;
   return true;
}
void egl_bind_hw_render(egl_ctx_data_t *egl, bool enable)
{ current = (enable && egl->use_hw_ctx) ? egl->hw_ctx : egl->ctx; }
void egl_swap_buffers(void *data)
{
   egl_ctx_data_t *egl = (egl_ctx_data_t*)data;
   swapped_ctx  = current;
   swapped_surf = egl->surf;
}

static void test_mode_switch(bool core)
{
   static gfx_ctx_drm_data_t drm;
   memset(&drm, 0, sizeof(drm));
   drm.gbm_surface      = (struct gbm_surface*)&gbm_old;
   drm.gbm_surface_dims = VIDEO_SCALE_PACK(640, 480);
   drm.fb_width         = 720;
   drm.fb_height        = 576;
   drm.bo               = (struct gbm_bo*)&a_bo;
   drm.max_swapchain_images = 3;
   drm.egl.ctx          = (EGLContext)&ctx_own;
   drm.egl.surf         = (EGLSurface)&surf_old;
   if (core)
   {
      drm.egl.hw_ctx     = (EGLContext)&ctx_core;
      drm.egl.use_hw_ctx = true;
   }
   current      = drm.egl.ctx;
   current_surf = drm.egl.surf;
   switch_mode  = true;
   gfx_ctx_drm_swap_buffers(&drm);
   switch_mode  = false;
   CHECK(drm.gbm_surface == (struct gbm_surface*)&gbm_new
         && swapped_surf == (EGLSurface)&surf_new,
         "the new surface is the one swapped");
   CHECK(swapped_ctx == (EGLContext)&ctx_own
         && current == (EGLContext)&ctx_own
         && current_surf == (EGLSurface)&surf_new,
         core ? "the driver's context is current, with a core's beside it"
              : "the driver's context is current");
}

int main(void)
{
   test_hdr_probe();
   test_mode_switch(false);
   test_mode_switch(true);
   if (failures)
      return 1;
   printf("PASS drm_ctx: the HDR probe, and a mode switch\n");
   return 0;
}
